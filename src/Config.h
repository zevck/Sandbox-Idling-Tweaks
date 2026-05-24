#pragma once

namespace MusicalChairnt::Config
{
    // Reads Data/SKSE/Plugins/MusicalChairnt.ini and resolves the excluded-faction
    // list. Call once after game data is loaded (kDataLoaded). NPCs in any excluded
    // faction are left to sandbox/move freely (servers, bards, guards, etc.).
    void Load();

    // Resolved excluded factions (empty until Load() runs).
    [[nodiscard]] const std::vector<RE::TESFaction*>& ExcludedFactions();
}
