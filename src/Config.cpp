#include "PCH.h"
#include "Config.h"

#include <SimpleIni.h>

#include <sstream>
#include <string>
#include <vector>

namespace MusicalChairnt::Config
{
    namespace
    {
        std::vector<RE::TESFaction*> g_excluded;
        bool g_logPackageChanges = false;
        bool g_logSeatChecks = false;

        constexpr auto kIniPath = "Data/SKSE/Plugins/MusicalChairnt.ini";
        constexpr auto kDefaultFactions = "JobInnServer";

        std::string trim(std::string_view a_in)
        {
            constexpr auto ws = " \t\r\n";
            const auto b = a_in.find_first_not_of(ws);
            if (b == std::string_view::npos) {
                return {};
            }
            const auto e = a_in.find_last_not_of(ws);
            return std::string{ a_in.substr(b, e - b + 1) };
        }

        // Accepts an EditorID ("JobInnServer") or a form id ("Plugin.esm|0x1A668").
        RE::TESFaction* resolve(const std::string& a_token)
        {
            if (const auto bar = a_token.find('|'); bar != std::string::npos) {
                const auto plugin = trim(a_token.substr(0, bar));
                const auto idStr = trim(a_token.substr(bar + 1));
                RE::FormID id = 0;
                try {
                    id = static_cast<RE::FormID>(std::stoul(idStr, nullptr, 16));
                } catch (...) {
                    return nullptr;
                }
                if (auto* dh = RE::TESDataHandler::GetSingleton()) {
                    return dh->LookupForm<RE::TESFaction>(id, plugin);
                }
                return nullptr;
            }
            return RE::TESForm::LookupByEditorID<RE::TESFaction>(a_token);
        }
    }

    const std::vector<RE::TESFaction*>& ExcludedFactions()
    {
        return g_excluded;
    }

    bool LogPackageChanges()
    {
        return g_logPackageChanges;
    }

    bool LogSeatChecks()
    {
        return g_logSeatChecks;
    }

    void Load()
    {
        g_excluded.clear();

        CSimpleIniA ini;
        ini.SetUnicode();
        if (ini.LoadFile(kIniPath) < 0) {
            logger::info("[config] {} not found; using default exclusion ({})", kIniPath, kDefaultFactions);
        }

        g_logPackageChanges = ini.GetBoolValue("Debug", "LogPackageChanges", false);
        g_logSeatChecks = ini.GetBoolValue("Debug", "LogSeatChecks", false);

        const std::string raw = ini.GetValue("Exclusions", "Factions", kDefaultFactions);

        std::stringstream ss(raw);
        std::string item;
        std::size_t requested = 0;
        while (std::getline(ss, item, ',')) {
            const auto tok = trim(item);
            if (tok.empty()) {
                continue;
            }
            ++requested;
            if (auto* f = resolve(tok)) {
                g_excluded.push_back(f);
                logger::info("[config] excluding faction '{}' -> {:08X}", tok, f->GetFormID());
            } else {
                logger::warn("[config] could not resolve faction '{}' "
                             "(EditorID needs the EditorID map; otherwise use Plugin.esm|0xID)",
                    tok);
            }
        }
        logger::info("[config] resolved {} of {} excluded factions", g_excluded.size(), requested);
    }
}
