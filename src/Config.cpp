#include "PCH.h"
#include "Config.h"

#include <SimpleIni.h>

#include <cctype>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace SIT::Config
{
    namespace
    {
        bool  g_holdSeats = true;
        bool  g_enableCounter = true;
        bool  g_enableCraftingGate = true;
        Level g_logLevel = Level::Info;
        std::string g_logActorFilter;

        std::vector<RE::TESFaction*> g_excluded;
        std::vector<RE::TESFaction*> g_counterFactions;
        std::vector<RE::FormID>      g_counterMarkers;
        std::vector<CraftingRule>    g_craftingRules;

        constexpr auto kIniPath = "Data/SKSE/Plugins/SandboxIdlingTweaks.ini";

        // Default smithing keyword set (vanilla crafting keyword EditorIDs). Alchemy/enchanting are
        // matched by furniture workbench type, not keywords (they have none).
        constexpr auto kDefaultSmithingKeywords =
            "CraftingSmithingForge, CraftingSmithingSkyforge, CraftingSmithingSharpeningWheel, "
            "CraftingSmithingArmorTable, CraftingTanningRack";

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

        // Accepts an EditorID ("JobInnServer") or "Plugin.esm|0x1A668". NOTE: the typed
        // LookupForm<T>/LookupByEditorID<T> do a form-type check that has no FORMTYPE for the
        // generic TESForm base, so for T == TESForm we must use the untyped overloads (otherwise
        // FormID lookups like a counter marker silently fail).
        template <class T>
        T* resolveForm(const std::string& a_token)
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
                    if constexpr (std::is_same_v<T, RE::TESForm>) {
                        return dh->LookupForm(id, plugin);
                    } else {
                        return dh->LookupForm<T>(id, plugin);
                    }
                }
                return nullptr;
            }
            if constexpr (std::is_same_v<T, RE::TESForm>) {
                return RE::TESForm::LookupByEditorID(a_token);
            } else {
                return RE::TESForm::LookupByEditorID<T>(a_token);
            }
        }

        void forEachToken(const std::string& a_raw, auto&& a_fn)
        {
            std::stringstream ss(a_raw);
            std::string item;
            while (std::getline(ss, item, ',')) {
                if (const auto tok = trim(item); !tok.empty()) {
                    a_fn(tok);
                }
            }
        }

        template <class T>
        void resolveFormList(CSimpleIniA& a_ini, const char* a_sec, const char* a_key,
            const char* a_default, const char* a_label, std::vector<T*>& a_out)
        {
            a_out.clear();
            forEachToken(a_ini.GetValue(a_sec, a_key, a_default), [&](const std::string& tok) {
                if (auto* f = resolveForm<T>(tok)) {
                    a_out.push_back(f);
                    logger::info("[config] {} '{}' -> {:08X}", a_label, tok, f->GetFormID());
                } else {
                    logger::warn("[config] could not resolve {} '{}' "
                                 "(EditorID needs the EditorID map; else use Plugin.esm|0xID)",
                        a_label, tok);
                }
            });
        }

        void resolveFormIDList(CSimpleIniA& a_ini, const char* a_sec, const char* a_key,
            const char* a_default, const char* a_label, std::vector<RE::FormID>& a_out)
        {
            a_out.clear();
            forEachToken(a_ini.GetValue(a_sec, a_key, a_default), [&](const std::string& tok) {
                if (auto* f = resolveForm<RE::TESForm>(tok)) {
                    a_out.push_back(f->GetFormID());
                    logger::info("[config] {} '{}' -> {:08X}", a_label, tok, f->GetFormID());
                } else {
                    logger::warn("[config] could not resolve {} '{}'", a_label, tok);
                }
            });
        }

        // TESFurniture workbench type, by name (case-insensitive) or raw 0-7. 0xFF = unrecognized.
        std::uint8_t benchTypeFromToken(std::string a_tok)
        {
            for (auto& c : a_tok) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            struct Entry { const char* name; std::uint8_t value; };
            constexpr Entry kTable[] = {
                { "none", 0 }, { "createobject", 1 }, { "smithingweapon", 2 }, { "enchanting", 3 },
                { "enchantingexperiment", 4 }, { "alchemy", 5 }, { "alchemyexperiment", 6 }, { "smithingarmor", 7 }
            };
            for (const auto& e : kTable) {
                if (a_tok == e.name) {
                    return e.value;
                }
            }
            try {
                if (const auto v = std::stoul(a_tok); v <= 7) {
                    return static_cast<std::uint8_t>(v);
                }
            } catch (...) {}
            return 0xFF;
        }

        void resolveBenchTypeList(CSimpleIniA& a_ini, const char* a_sec, const char* a_key,
            const char* a_default, const char* a_label, std::vector<std::uint8_t>& a_out)
        {
            a_out.clear();
            forEachToken(a_ini.GetValue(a_sec, a_key, a_default), [&](const std::string& tok) {
                if (const auto bt = benchTypeFromToken(tok); bt <= 7) {
                    a_out.push_back(bt);
                    logger::info("[config] {} bench type '{}' -> {}", a_label, tok, bt);
                } else {
                    logger::warn("[config] unknown {} bench type '{}'", a_label, tok);
                }
            });
        }

        Level levelFromToken(std::string a_tok)
        {
            for (auto& c : a_tok) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (a_tok == "off")   return Level::Off;
            if (a_tok == "debug") return Level::Debug;
            if (a_tok == "trace") return Level::Trace;
            if (a_tok != "info") {
                logger::warn("[config] unknown LogLevel '{}' - using 'info'", a_tok);
            }
            return Level::Info;
        }

        // Opens the INI, or reports why it couldn't. Missing file = defaults (not an error).
        bool openIni(CSimpleIniA& a_ini)
        {
            a_ini.SetUnicode();
            if (a_ini.LoadFile(kIniPath) < 0) {
                logger::warn("[config] {} not found or unreadable - using built-in defaults", kIniPath);
                return false;
            }
            return true;
        }
    }

    Level LogLevel() { return g_logLevel; }
    bool  LogAtLeast(Level a_level) { return static_cast<int>(g_logLevel) >= static_cast<int>(a_level); }
    const std::string& LogActorFilter() { return g_logActorFilter; }

    // Plain INI values only -- no form lookups, so this is safe at plugin load (before game data).
    void LoadSettings()
    {
        CSimpleIniA ini;
        openIni(ini);

        g_logLevel = levelFromToken(ini.GetValue("Debug", "LogLevel", "info"));
        g_logActorFilter = trim(ini.GetValue("Debug", "LogActorFilter", ""));

        g_holdSeats = ini.GetBoolValue("General", "HoldSeats", true);
        g_enableCounter = ini.GetBoolValue("Counter", "EnableCounter", true);
        g_enableCraftingGate = ini.GetBoolValue("Professions", "EnableCraftingGate", true);
    }

    bool HoldSeats() { return g_holdSeats; }
    bool EnableCounter() { return g_enableCounter; }
    bool EnableCraftingGate() { return g_enableCraftingGate; }
    const std::vector<RE::TESFaction*>& ExcludedFactions() { return g_excluded; }
    const std::vector<RE::TESFaction*>& CounterFactions() { return g_counterFactions; }
    const std::vector<RE::FormID>& CounterMarkers() { return g_counterMarkers; }
    const std::vector<CraftingRule>& CraftingRules() { return g_craftingRules; }

    // Faction/keyword/marker lookups. Requires game data -> kDataLoaded, not plugin load.
    void ResolveForms()
    {
        CSimpleIniA ini;
        openIni(ini);

        resolveFormList<RE::TESFaction>(ini, "Exclusions", "Factions", "JobInnServer, JobBlacksmithFaction", "excluded faction", g_excluded);
        resolveFormList<RE::TESFaction>(ini, "Counter", "CounterFactions", "JobInnkeeperFaction", "counter faction", g_counterFactions);
        resolveFormIDList(ini, "Counter", "CounterMarkers", "CounterBarLeanMarker, Skyrim.esm|0x6CF36", "counter marker", g_counterMarkers);

        // Crafting station categories -> factions allowed to use them. Every category is identified
        // the same way: a keyword list AND/OR a workbench-type list (a station matches on either).
        // Smithing uses keywords (forge/grindstone/workbench/tanning can't be told from a cookpot by
        // workbench type alone); alchemy/enchanting tables carry no crafting keyword so they use the
        // workbench type. The defaults reflect that, but any category can use either mechanism.
        g_craftingRules.clear();
        const auto addRule = [&](const char* a_kwKey, const char* a_kwDef, const char* a_btKey,
                                 const char* a_btDef, const char* a_facKey, const char* a_facDef,
                                 const char* a_label) {
            CraftingRule r;
            r.name = a_label;
            resolveFormList<RE::BGSKeyword>(ini, "Professions", a_kwKey, a_kwDef, a_label, r.keywords);
            resolveBenchTypeList(ini, "Professions", a_btKey, a_btDef, a_label, r.benchTypes);
            resolveFormList<RE::TESFaction>(ini, "Professions", a_facKey, a_facDef, a_label, r.factions);
            g_craftingRules.push_back(std::move(r));
        };
        addRule("SmithingKeywords", kDefaultSmithingKeywords, "SmithingBenchTypes", "",
            "SmithingFactions", "JobBlacksmithFaction", "smithing");
        addRule("AlchemyKeywords", "", "AlchemyBenchTypes", "Alchemy, AlchemyExperiment",
            "AlchemyFactions", "JobApothecaryFaction, JobCourtWizardFaction, JobSpellFaction, CollegeofWinterholdFaction", "alchemy");
        addRule("EnchantingKeywords", "", "EnchantingBenchTypes", "Enchanting, EnchantingExperiment",
            "EnchantingFactions", "JobCourtWizardFaction, JobSpellFaction, CollegeofWinterholdFaction", "enchanting");

        logger::info("[config] resolved: {} excluded factions, {} counter factions, {} counter markers, "
                     "{} crafting rules", g_excluded.size(), g_counterFactions.size(),
            g_counterMarkers.size(), g_craftingRules.size());

        // An empty list where the user asked for entries means every EditorID failed to resolve --
        // usually a missing mod or a typo. Call it out loudly; it silently disables the feature.
        if (g_excluded.empty()) {
            logger::warn("[config] NO excluded factions resolved - every NPC will be managed");
        }
        if (g_enableCounter && (g_counterFactions.empty() || g_counterMarkers.empty())) {
            logger::warn("[config] EnableCounter is on but counter factions/markers are empty - "
                         "innkeepers will NOT be steered to the bar");
        }
        if (g_enableCraftingGate) {
            for (std::size_t i = 0; i < g_craftingRules.size(); ++i) {
                const auto& r = g_craftingRules[i];
                if (r.keywords.empty() && r.benchTypes.empty()) {
                    logger::warn("[config] crafting rule #{} matches nothing (no keywords, no bench types)", i);
                }
            }
        }
    }
}
