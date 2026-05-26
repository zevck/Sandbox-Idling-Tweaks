#pragma once

namespace MusicalChairnt::Config
{
    // Reads Data/SKSE/Plugins/MusicalChairnt.ini and resolves the excluded-faction
    // list. Call once after game data is loaded (kDataLoaded). NPCs in any excluded
    // faction are left to sandbox/move freely (servers, bards, guards, etc.).
    void Load();

    // Resolved excluded factions (empty until Load() runs): sandbox freely, unmanaged.
    [[nodiscard]] const std::vector<RE::TESFaction*>& ExcludedFactions();

    // "Counter" factions: restricted to the CounterMarkers below (e.g. innkeepers behind a bar).
    [[nodiscard]] const std::vector<RE::TESFaction*>& CounterFactions();

    // Base-form FormIDs that count as "the counter" (e.g. CounterBarLeanMarker). Counter-faction
    // NPCs are steered only to candidates whose base form is one of these.
    [[nodiscard]] const std::vector<RE::FormID>& CounterMarkers();

    // [Conversations] - the actual anti-"musical chairs" fix. NPCs stand up off furniture to
    // initiate idle NPC<->NPC conversations; mods (e.g. Realistic Conversations) raise the
    // social-conversation chance GMSTs so this happens constantly. When SetConversationChance
    // is true, we force fAISocialchanceForConversation / ...Interior to the values below at
    // game load. 0 = no NPC<->NPC conversations (NPCs stay seated).
    [[nodiscard]] bool SetConversationChance();
    [[nodiscard]] float ConversationChance();          // fAISocialchanceForConversation
    [[nodiscard]] float ConversationChanceInterior();  // fAISocialchanceForConversationInterior

    // Applies the conversation-chance GMSTs above (when SetConversationChance). Call after game
    // data is loaded (kDataLoaded) and on each game load (kPostLoadGame/kNewGame), since a save
    // can restore the value baked into it.
    void ApplyConversationSettings();

    // [Debug] LogPackageChanges - install the per-actor package-change logger.
    [[nodiscard]] bool LogPackageChanges();

    // [Debug] LogSeatChecks - log when a managed NPC's current seat isn't found in
    // the candidate list (the "thinks the seat is invalid" case) for diagnosis.
    [[nodiscard]] bool LogSeatChecks();
}
