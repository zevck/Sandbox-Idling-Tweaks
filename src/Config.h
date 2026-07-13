#pragma once

namespace SIT::Config
{
    // Config load is split in two because the hooks (and the startup banner) run at plugin-load,
    // long before game data exists:
    //   LoadSettings() - plain INI values (toggles, numbers, log level). Safe at plugin load.
    //   ResolveForms() - faction/keyword/marker lookups. Needs game data -> call at kDataLoaded.
    void LoadSettings();
    void ResolveForms();

    // [General] -----------------------------------------------------------------
    // HoldSeats: keep a managed NPC on its committed seat instead of letting the engine re-pick
    // (= the anti-"musical chairs" behavior). false = vanilla seat selection.
    [[nodiscard]] bool HoldSeats();

    // Excluded factions sandbox/move freely, fully unmanaged (inn servers, bards, guards, etc.).
    [[nodiscard]] const std::vector<RE::TESFaction*>& ExcludedFactions();

    // [Counter] -----------------------------------------------------------------
    [[nodiscard]] bool EnableCounter();
    // "Counter" factions (innkeepers): steered to a CounterMarker (the bar).
    [[nodiscard]] const std::vector<RE::TESFaction*>& CounterFactions();
    // Base-form FormIDs that count as "the counter" (e.g. CounterBarLeanMarker).
    [[nodiscard]] const std::vector<RE::FormID>& CounterMarkers();

    // [Professions] -------------------------------------------------------------
    // Crafting gate: each rule maps a set of furniture keywords (a station category) to the
    // factions allowed to use it. A managed NPC may only sandbox at a station whose category it
    // has a matching faction for (followers are always exempt) -- so random NPCs don't start
    // using a forge / alchemy lab / enchanter they have no business at.
    struct CraftingRule
    {
        std::string                  name;        // "smithing" / "alchemy" / "enchanting" -- for logs
        std::vector<RE::BGSKeyword*> keywords;    // furniture carrying any of these is in this category
        std::vector<std::uint8_t>    benchTypes;  // ...OR whose TESFurniture workbench type is one of these
        std::vector<RE::TESFaction*> factions;    // ...and only members of these may use it
    };
    [[nodiscard]] bool EnableCraftingGate();
    [[nodiscard]] const std::vector<CraftingRule>& CraftingRules();

    // NOTE: there was a [Stabilize] KeepSeated option here that tried to stop settled NPCs briefly
    // standing up. It was REMOVED (2026-06-07): it hooked the wrong engine function -- what looked
    // like the sandbox idle-duration setter actually widens two floats in HighProcessData's social /
    // talk-timer cluster (right before checkToTalkTimer = fAISocialTimerForConversationsMin), so it
    // could never prevent a stand-up. Fixing it needs the real consumer of the sandbox activity
    // duration (exec+0x68), which is still unidentified. See memory `re-findings-sandbox-hooks`.

    // [Debug] -------------------------------------------------------------------
    // Verbosity. Higher levels are for bug reports, not normal play.
    //   Off   - errors + warnings only
    //   Info  - startup banner, hook status, resolved config (default; near-zero cost)
    //   Debug - + each managed NPC's placement decision
    //   Trace - + candidate dumps, idle-scheduler overrides, and AI package changes
    //           (Trace installs an extra per-frame hook -- slower, so only for reports)
    enum class Level
    {
        Off = 0,
        Info = 1,
        Debug = 2,
        Trace = 3
    };
    [[nodiscard]] Level LogLevel();
    [[nodiscard]] bool  LogAtLeast(Level a_level);

    // Optional: restrict the per-NPC logs (Debug/Trace) to actors whose name contains this string,
    // or whose FormID matches (8 hex digits). Empty = log every managed NPC. Keeps a bug-report log
    // small and readable when the reporter knows which NPC misbehaves.
    [[nodiscard]] const std::string& LogActorFilter();
}
