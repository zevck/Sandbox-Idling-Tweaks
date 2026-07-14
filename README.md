S.I.T - Sandbox Idling Tweaks is an SKSE mod that adjusts sandboxing behavior with the goal of preventing NPCs from randomly shuffling around for no reason. NPCs will pick a chair and stay there until something else (like package changes) make them move. Also includes an INI to restrict certain factions to certain furniture. This mod is a WIP.

# What it does

- Set NPCs to hold their seat so they don't wander around randomly (Enabled by default)
- Exclude NPC factions from holding their seat. `JobInnServer` and `JobBlacksmithFaction` are excluded by default so they can perform their jobs.
- Force innkeepers to stay behind the bar instead of wandering away or sitting in front. (Enabled by default)
- Restrict crafting table furniture by faction so random civilians don't start messing around with enchanting tables, etc. See the INI for more details. (Enabled by default)

Some mods will trigger NPCs to randomly stand up, but if HoldSeats is enabled the NPC will sit back down where they were instead of wandering to a different spot.

# Requirements
- SKSE
- Address Library

# Config
```ini
; ============================================================================
;  Sandbox Idling Tweaks (SIT)
;  Factions/keywords/markers are EditorIDs or Plugin.esm|0xFormID, comma-separated.
; ============================================================================

[General]
; Keep NPCs in one spot instead of constantly hopping between chairs. false = vanilla.
HoldSeats = true

[Exclusions]
; NPCs in these factions are left free to roam and work (innkeeper staff, bards, guards...).
; Everyone else stays put. Followers always stay put even if listed here.
Factions = JobInnServer, JobBlacksmithFaction

[Counter]
; Send innkeepers to the bar instead of wandering. If there's no bar spot nearby they sit normally.
EnableCounter   = true
CounterFactions = JobInnkeeperFaction
CounterMarkers  = CounterBarLeanMarker, Skyrim.esm|0x6CF36

[Professions]
; Stop random NPCs from using crafting stations they have no business at (a forge, alchemy lab,
; enchanter). Only NPCs in the listed factions may use each station type.
EnableCraftingGate = true

; Smithing
SmithingKeywords   = CraftingSmithingForge, CraftingSmithingSkyforge, CraftingSmithingSharpeningWheel, CraftingSmithingArmorTable, CraftingTanningRack
SmithingBenchTypes =
SmithingFactions   = JobBlacksmithFaction

; Alchemy
AlchemyKeywords    =
AlchemyBenchTypes  = Alchemy, AlchemyExperiment
AlchemyFactions    = JobApothecaryFaction, JobCourtWizardFaction, JobSpellFaction, CollegeofWinterholdFaction

; Enchanting
EnchantingKeywords   =
EnchantingBenchTypes = Enchanting, EnchantingExperiment
EnchantingFactions   = JobCourtWizardFaction, JobSpellFaction, CollegeofWinterholdFaction

; A station is matched by keyword OR bench type. Bench type names:
; CreateObject, SmithingWeapon, SmithingArmor, Enchanting, EnchantingExperiment, Alchemy, AlchemyExperiment

[Debug]
; How much detail goes in the log. Log file:
;   Documents\My Games\Skyrim Special Edition\SKSE\SandboxIdlingTweaks.log
;   off   = problems only
;   info  = startup + settings (default, no performance cost)
;   debug = + which NPCs are managed, which spot each picks, and innkeeper/bar decisions
;   trace = + every candidate spot with the reason it was allowed or blocked, plus AI packages.
;           Slower. USE THIS WHEN REPORTING A BUG, and attach the whole log.
LogLevel = info

; Optional: only log one NPC, to keep a bug report readable. Their name (or part of it),
; or an 8-digit FormID. Leave blank to log every NPC.
LogActorFilter =
```