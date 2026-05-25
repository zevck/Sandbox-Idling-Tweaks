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
        std::vector<RE::TESFaction*> g_counter;
        std::vector<RE::FormID>      g_counterMarkers;
        bool g_logPackageChanges = false;
        bool g_logSeatChecks = false;
        bool g_setConversationChance = true;
        float g_conversationChance = 0.0f;
        float g_conversationChanceInterior = 0.0f;

        constexpr auto kIniPath = "Data/SKSE/Plugins/MusicalChairnt.ini";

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

        // Resolves an EditorID or "Plugin.esm|0xID" to a base-form FormID (0 on failure).
        RE::FormID resolveFormID(const std::string& a_token)
        {
            RE::TESForm* form = nullptr;
            if (const auto bar = a_token.find('|'); bar != std::string::npos) {
                const auto plugin = trim(a_token.substr(0, bar));
                const auto idStr = trim(a_token.substr(bar + 1));
                try {
                    const auto id = static_cast<RE::FormID>(std::stoul(idStr, nullptr, 16));
                    if (auto* dh = RE::TESDataHandler::GetSingleton()) {
                        form = dh->LookupForm(id, plugin);
                    }
                } catch (...) {
                    return 0;
                }
            } else {
                form = RE::TESForm::LookupByEditorID(a_token);
            }
            return form ? form->GetFormID() : 0;
        }

        void resolveList(CSimpleIniA& a_ini, const char* a_section, const char* a_key,
            const char* a_default, const char* a_label, std::vector<RE::TESFaction*>& a_out)
        {
            a_out.clear();
            const std::string raw = a_ini.GetValue(a_section, a_key, a_default);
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
                    a_out.push_back(f);
                    logger::info("[config] {} faction '{}' -> {:08X}", a_label, tok, f->GetFormID());
                } else {
                    logger::warn("[config] could not resolve {} faction '{}' "
                                 "(EditorID needs the EditorID map; otherwise use Plugin.esm|0xID)",
                        a_label, tok);
                }
            }
            logger::info("[config] resolved {} of {} {} factions", a_out.size(), requested, a_label);
        }
    }

    const std::vector<RE::TESFaction*>& ExcludedFactions() { return g_excluded; }
    const std::vector<RE::TESFaction*>& CounterFactions() { return g_counter; }
    const std::vector<RE::FormID>& CounterMarkers() { return g_counterMarkers; }
    bool LogPackageChanges() { return g_logPackageChanges; }
    bool LogSeatChecks() { return g_logSeatChecks; }
    bool SetConversationChance() { return g_setConversationChance; }
    float ConversationChance() { return g_conversationChance; }
    float ConversationChanceInterior() { return g_conversationChanceInterior; }

    void ApplyConversationSettings()
    {
        if (!g_setConversationChance) {
            return;
        }
        auto* gmsts = RE::GameSettingCollection::GetSingleton();
        if (!gmsts) {
            logger::warn("[config] GameSettingCollection unavailable; cannot set conversation chance");
            return;
        }
        const auto apply = [&](const char* a_name, float a_value) {
            if (auto* setting = gmsts->GetSetting(a_name)) {
                const float old = setting->GetFloat();
                setting->data.f = a_value;
                logger::info("[config] {} {} -> {}", a_name, old, a_value);
            } else {
                logger::warn("[config] GMST '{}' not found", a_name);
            }
        };
        apply("fAISocialchanceForConversation", g_conversationChance);
        apply("fAISocialchanceForConversationInterior", g_conversationChanceInterior);
    }

    void Load()
    {
        CSimpleIniA ini;
        ini.SetUnicode();
        if (ini.LoadFile(kIniPath) < 0) {
            logger::info("[config] {} not found; using defaults", kIniPath);
        }

        g_logPackageChanges = ini.GetBoolValue("Debug", "LogPackageChanges", false);
        g_logSeatChecks = ini.GetBoolValue("Debug", "LogSeatChecks", false);

        g_setConversationChance = ini.GetBoolValue("Conversations", "SetConversationChance", true);
        g_conversationChance = static_cast<float>(
            ini.GetDoubleValue("Conversations", "ConversationChance", 0.0));
        g_conversationChanceInterior = static_cast<float>(
            ini.GetDoubleValue("Conversations", "ConversationChanceInterior", 0.0));
        logger::info("[config] SetConversationChance={} ({}, interior {})",
            g_setConversationChance, g_conversationChance, g_conversationChanceInterior);

        // Fully excluded -> sandbox freely (inn servers, etc.)
        resolveList(ini, "Exclusions", "Factions", "JobInnServer", "excluded", g_excluded);
        // Restricted to the counter markers below (e.g. innkeepers at the bar).
        resolveList(ini, "Roles", "CounterFactions", "JobInnkeeperFaction", "counter", g_counter);

        // Base forms that count as "the counter" - default the vanilla CounterBarLeanMarker.
        g_counterMarkers.clear();
        const std::string markers = ini.GetValue("Roles", "CounterMarkers",
            "CounterBarLeanMarker, Skyrim.esm|0x6CF36");
        std::stringstream ms(markers);
        std::string mitem;
        while (std::getline(ms, mitem, ',')) {
            const auto tok = trim(mitem);
            if (tok.empty()) {
                continue;
            }
            if (const auto fid = resolveFormID(tok); fid != 0) {
                g_counterMarkers.push_back(fid);
                logger::info("[config] counter marker '{}' -> {:08X}", tok, fid);
            } else {
                logger::warn("[config] could not resolve counter marker '{}'", tok);
            }
        }
    }
}
