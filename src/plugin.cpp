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
        const auto path = *dir / "SandboxIdlingTweaks.log";

        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
        auto log = std::make_shared<spdlog::logger>("global", std::move(sink));
        log->set_level(spdlog::level::info);
        log->flush_on(spdlog::level::info);  // flush every line: a CTD must not lose the tail

        spdlog::set_default_logger(std::move(log));
        spdlog::set_pattern("[%H:%M:%S.%e] [%l] %v");
    }

    std::string_view RuntimeName()
    {
        switch (REL::Module::GetRuntime()) {
        case REL::Module::Runtime::SE: return "SE";
        case REL::Module::Runtime::AE: return "AE";
        case REL::Module::Runtime::VR: return "VR";
        default:                       return "unknown";
        }
    }

    std::string_view LevelName(SIT::Config::Level a_level)
    {
        using L = SIT::Config::Level;
        switch (a_level) {
        case L::Off:   return "off";
        case L::Debug: return "debug";
        case L::Trace: return "trace";
        default:       return "info";
        }
    }

    // Everything a bug report needs in the first few lines: what build, what game, what settings.
    void LogBanner(const SKSE::LoadInterface* a_skse)
    {
        const auto* decl = SKSE::PluginDeclaration::GetSingleton();
        const auto  ver = decl ? decl->GetVersion().string() : std::string{ "?" };

        logger::info("======================================================================");
        logger::info(" Sandbox Idling Tweaks v{}  [ALPHA]", ver);
        logger::info(" Game    : {} {}", RuntimeName(), REL::Module::get().version().string());
        logger::info(" SKSE    : {}", REL::Version::unpack(a_skse->SKSEVersion()).string());
        logger::info(" LogLevel: {}", LevelName(SIT::Config::LogLevel()));
        if (!SIT::Config::LogActorFilter().empty()) {
            logger::info(" LogActorFilter: '{}'", SIT::Config::LogActorFilter());
        }
        logger::info(" Report issues with LogLevel = trace and this whole file attached.");
        logger::info("======================================================================");
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);
    SetupLog();

    // Settings first: the log level has to be known before anything worth logging happens. Form
    // lookups can't run yet (no game data), so those wait for kDataLoaded.
    SIT::Config::LoadSettings();
    if (SIT::Config::LogLevel() == SIT::Config::Level::Off) {
        spdlog::default_logger()->set_level(spdlog::level::warn);  // warnings + errors only
    }

    LogBanner(a_skse);

    // Core behaviour (stay-put / counter / crafting gate). All runtimes.
    SIT::Hooks::Install();

    // Trace-only: per-frame AI package tracing. Costs a hook on a hot path, so it is not installed
    // unless someone is actually diagnosing something.
    if (SIT::Config::LogAtLeast(SIT::Config::Level::Trace)) {
        SIT::Hooks::InstallPackageLogger();
    } else {
        logger::info("[hook] package tracer    : off (needs LogLevel = trace)");
    }

    SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* a_msg) {
        if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
            SIT::Config::ResolveForms();
            logger::info("[ready] HoldSeats={} Counter={} CraftingGate={}",
                SIT::Config::HoldSeats(), SIT::Config::EnableCounter(),
                SIT::Config::EnableCraftingGate());
        }
    });

    return true;
}
