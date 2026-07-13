#include "PCH.h"
#include "Hooks.h"
#include "Config.h"

#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <Windows.h>
#include <detours/detours.h>

#include <atomic>
#include <cctype>
#include <format>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

// ============================================================================
//  Reverse-engineering notes (see project memory `re-findings-sandbox-hooks`)
//
//  Vanilla sandbox furniture cycle (class BGSProcedureSandbox):
//    orchestrator  SE FUN_14041e3c0 / AE FUN_140478ad0  RELOCATION_ID(28271, 29010)
//    search/build  SE FUN_1404207f0 / AE FUN_14047aec0  RELOCATION_ID(28280, 29028)
//    SELECTOR      SE FUN_14041e940 / AE FUN_140479230  RELOCATION_ID(28272, 29011)
//        - re-scores every candidate and returns the best index (0xFFFFFFFF=none).
//          Re-scoring here is what makes NPCs seat-hop ("musical chairs"). We wrap it.
//    filter        SE FUN_14041f360 / AE FUN_140479c00  RELOCATION_ID(28275, 29021)
//        - per-candidate accept/reject (already calls TESObjectREFR::IsAnOwner).
//
//  Detours sizes the trampoline by disassembling the prologue, so one inline hook works on
//  every runtime despite differing SE/AE/VR prologues.
//
//  BGSProcedureSandboxExecState field offsets (identical on SE 1.5.97 & AE 1.6.1170):
// ============================================================================

namespace SIT
{
    namespace ExecState
    {
        constexpr std::size_t kCandidateArray = 0x10;  // ptr to candidate entries
        constexpr std::size_t kCandidateCount = 0x20;  // uint32 entry count
        constexpr std::size_t kCurrentHandle  = 0x80;  // ObjectRefHandle (u32) of occupied target

        constexpr std::size_t kEntryStride = 0x10;     // bytes per candidate entry
        constexpr std::size_t kEntryHandle = 0x00;     // ObjectRefHandle (u32) within an entry
        constexpr std::size_t kEntryType   = 0x04;     // int32 activity/category (0/3 Sit,1 Sleep,5 idle,6 Lean)
    }

    constexpr std::uint32_t kNone = 0xFFFFFFFFu;

    template <class T>
    [[nodiscard]] T read_at(std::uintptr_t a_base, std::size_t a_off) noexcept
    {
        return *reinterpret_cast<T*>(a_base + a_off);
    }

    using SelectorFn = std::uint32_t (*)(std::uintptr_t a_execState, std::uintptr_t a_actor);
    static SelectorFn RealSelector = nullptr;

    static std::atomic<bool> g_firstLogged{ false };

    std::string_view EditorIDOf(RE::TESForm* a_form)
    {
        if (!a_form) {
            return "<none>";
        }
        const char* edid = a_form->GetFormEditorID();
        return (edid && edid[0] != '\0') ? std::string_view{ edid } : "<no-edid>";
    }

    // Whether SIT manages this NPC's sandbox placement.
    //   - Followers / player-teammates: always managed (a recruited server stays with you).
    //   - Excluded-faction NPCs (inn servers, bards, guards, ...): unmanaged, sandbox freely.
    //   - Everyone else (patrons): managed.
    // a_reason is only filled when non-null, so the hot path (which passes nothing) costs nothing.
    bool ShouldManage(RE::Actor* a_actor, std::string* a_reason = nullptr)
    {
        if (!a_actor) {
            if (a_reason) *a_reason = "managed (no actor)";
            return true;
        }
        if (a_actor->IsPlayerTeammate()) {
            if (a_reason) *a_reason = "managed (follower override)";
            return true;
        }
        for (auto* faction : Config::ExcludedFactions()) {
            if (faction && a_actor->IsInFaction(faction)) {
                if (a_reason) {
                    *a_reason = std::format("UNMANAGED (in excluded faction {})", EditorIDOf(faction));
                }
                return false;
            }
        }
        if (a_reason) *a_reason = "managed";
        return true;
    }

    bool IsCounterNPC(RE::Actor* a_actor)
    {
        if (!a_actor || a_actor->IsPlayerTeammate()) {
            return false;  // a recruited innkeeper follows you, doesn't man a bar
        }
        for (auto* f : Config::CounterFactions()) {
            if (f && a_actor->IsInFaction(f)) {
                return true;
            }
        }
        return false;
    }

    // The per-NPC logs fire on a hot path for every sandboxing actor in the cell -- wolves, chickens
    // and horses included -- so an unfiltered tavern log is thousands of useless lines. Honour the
    // configured actor filter: 8 hex digits = FormID, anything else = case-insensitive name substring.
    bool ShouldLogActor(RE::Actor* a_actor)
    {
        const auto& filter = Config::LogActorFilter();
        if (filter.empty()) {
            return true;
        }
        if (filter.size() == 8 && filter.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
            try {
                return a_actor->GetFormID() == static_cast<RE::FormID>(std::stoul(filter, nullptr, 16));
            } catch (...) {
                return false;
            }
        }
        const char* raw = a_actor->GetDisplayFullName();
        const auto lower = [](std::string s) {
            for (auto& c : s) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return s;
        };
        return lower(raw ? raw : "").find(lower(filter)) != std::string::npos;
    }

    // "Is this NPC even mine, and why?" -- the first thing you need when someone reports that the
    // wrong NPC is (or isn't) being held. Logged once per actor.
    void LogManageOnce(RE::Actor* a_actor)
    {
        if (!Config::LogAtLeast(Config::Level::Debug) || !ShouldLogActor(a_actor)) {
            return;
        }
        static std::mutex s_mtx;
        static std::unordered_set<RE::FormID> s_seen;
        std::scoped_lock lk(s_mtx);
        if (!s_seen.insert(a_actor->GetFormID()).second) {
            return;
        }
        std::string why;
        ShouldManage(a_actor, &why);
        logger::info("[manage] {} ({:08X}): {}", a_actor->GetDisplayFullName(), a_actor->GetFormID(), why);
    }

    // Per-actor committed seat (the candidate ObjectRefHandle the NPC settled on). The sandbox
    // ends the sit activity, the NPC stands (clearing the occupied handle), then the selector
    // re-picks -- usually a *different* seat (= musical chairs). Steering back to the committed
    // handle holds them at one spot.
    static std::mutex g_seatMtx;
    static std::unordered_map<RE::FormID, std::uint32_t> g_chosenSeat;

    std::uint32_t HookSelector(std::uintptr_t a_execState, std::uintptr_t a_actor)
    {
        auto* actor = reinterpret_cast<RE::Actor*>(a_actor);
        const bool isActor = actor && actor->GetFormType() == RE::FormType::ActorCharacter;

        if (!g_firstLogged.exchange(true, std::memory_order_relaxed)) {
            logger::info("[hook] selector fired for the first time - hook is live (sample actor: {})",
                isActor ? actor->GetDisplayFullName() : "<non-actor>");
        }

        const std::uint32_t enginePick = RealSelector(a_execState, a_actor);

        if (!isActor || !ShouldManage(actor)) {
            if (isActor) {
                LogManageOnce(actor);  // excluded NPCs are few, and "why is X unmanaged" is a real report
            }
            return enginePick;  // non-actor or role-excluded -> vanilla sandbox
        }

        const auto curHandle = read_at<std::uint32_t>(a_execState, ExecState::kCurrentHandle);
        const auto arr = read_at<std::uintptr_t>(a_execState, ExecState::kCandidateArray);
        const auto count = read_at<std::uint32_t>(a_execState, ExecState::kCandidateCount);

        constexpr std::uint32_t kMaxCandidates = 512;
        if (arr == 0 || count == 0 || count > kMaxCandidates) {
            if (count > kMaxCandidates) {
                static std::atomic<bool> s_warned{ false };
                if (!s_warned.exchange(true, std::memory_order_relaxed)) {
                    logger::warn("[hook] implausible candidate count ({}) - exec-state offsets likely don't "
                                 "match runtime {}; disabled on this version",
                        count, REL::Module::get().version().string());
                }
            }
            return enginePick;
        }

        const auto entryAt = [&](std::uint32_t idx) {
            return arr + static_cast<std::uintptr_t>(idx) * ExecState::kEntryStride;
        };
        const auto handleAt = [&](std::uint32_t idx) {
            return read_at<std::uint32_t>(entryAt(idx), ExecState::kEntryHandle);
        };
        const auto typeAt = [&](std::uint32_t idx) {
            return read_at<std::uint32_t>(entryAt(idx), ExecState::kEntryType);
        };
        const auto refAt = [&](std::uint32_t idx) -> RE::NiPointer<RE::TESObjectREFR> {
            RE::NiPointer<RE::TESObjectREFR> ref;
            RE::RefHandle rh = handleAt(idx);
            RE::LookupReferenceByHandle(rh, ref);
            return ref;
        };
        const auto findIdx = [&](std::uint32_t h) {
            if (h != 0) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    if (handleAt(i) == h) {
                        return i;
                    }
                }
            }
            return kNone;
        };

        const RE::FormID id = actor->GetFormID();

        const auto isCounterMarker = [&](std::uint32_t idx) {
            auto ref = refAt(idx);
            if (ref) {
                if (auto* base = ref->GetBaseObject()) {
                    const auto bf = base->GetFormID();
                    for (const auto m : Config::CounterMarkers()) {
                        if (m == bf) {
                            return true;
                        }
                    }
                }
            }
            return false;
        };

        // Crafting gate: a candidate carrying a station-category keyword is allowed only if the NPC
        // is in one of that category's factions (e.g. forges -> JobBlacksmithFaction). Followers are
        // NOT exempt -- they're the worst offenders for idling at random crafting stations. Furniture
        // with no gated keyword/bench type is always allowed.
        // a_why is only filled when non-null (i.e. only while logging), so the hot path pays nothing.
        const auto allowedWhy = [&](std::uint32_t idx, std::string* a_why) -> bool {
            if (idx >= count) {
                return false;
            }
            if (!Config::EnableCraftingGate()) {
                return true;
            }
            auto ref = refAt(idx);
            if (!ref) {
                return true;
            }
            auto* base = ref->GetBaseObject();
            auto* furn = base ? base->As<RE::TESFurniture>() : nullptr;
            if (!furn) {
                return true;  // not furniture -> not a gated station
            }
            const auto benchType = static_cast<std::uint8_t>(furn->workBenchData.benchType.get());
            for (const auto& rule : Config::CraftingRules()) {
                bool match = false;
                for (auto* kw : rule.keywords) {  // smithing: identified by keyword
                    if (kw && furn->HasKeyword(kw)) {
                        match = true;
                        break;
                    }
                }
                for (auto bt : rule.benchTypes) {  // alchemy/enchanting: identified by workbench type
                    if (!match && bt == benchType) {
                        match = true;
                    }
                }
                if (!match) {
                    continue;
                }
                for (auto* f : rule.factions) {  // station of this category -> need a matching faction
                    if (f && actor->IsInFaction(f)) {
                        return true;
                    }
                }
                if (a_why) {  // name the rule AND the faction they'd need -- that's the actionable bit
                    std::string need;
                    for (auto* f : rule.factions) {
                        if (!f) {
                            continue;
                        }
                        if (!need.empty()) {
                            need += " / ";
                        }
                        need += EditorIDOf(f);
                    }
                    *a_why = std::format("{} station, needs {}", rule.name,
                        need.empty() ? std::string{ "<no faction configured>" } : need);
                }
                return false;  // wrong profession at a workstation -> blocked
            }
            return true;  // not a gated station
        };
        const auto allowed = [&](std::uint32_t idx) { return allowedWhy(idx, nullptr); };

        // Animals only ever get idle-marker candidates (type 2/4); real furniture users have a
        // sit/sleep/lean (0/1/3/6). Logging only the latter drops the wolf/chicken noise that made
        // earlier logs unreadable -- unless an explicit actor filter is set, in which case log it all.
        const auto usesFurniture = [&] {
            for (std::uint32_t i = 0; i < count; ++i) {
                if (const auto t = typeAt(i); t == 0 || t == 1 || t == 3 || t == 6) {
                    return true;
                }
            }
            return false;
        };
        const bool logThisActor = ShouldLogActor(actor) &&
                                  (usesFurniture() || !Config::LogActorFilter().empty());

        if (logThisActor) {
            LogManageOnce(actor);
        }

        // Per-actor candidate dump (re-dumped when the list size changes): each candidate's type +
        // resolved base, AND whether the crafting gate allows it. The gate verdict is the whole point:
        // "[seat] ... blocked-repick" tells you a candidate was rejected but never which one or why.
        if (Config::LogAtLeast(Config::Level::Trace) && logThisActor) {
            static std::mutex s_dumpMtx;
            static std::unordered_map<RE::FormID, std::uint32_t> s_dumped;
            std::scoped_lock dlk(s_dumpMtx);
            auto& last = s_dumped.try_emplace(id, kNone).first->second;
            if (last != count) {
                last = count;
                const char* anm = actor->GetDisplayFullName();
                for (std::uint32_t i = 0; i < count; ++i) {
                    auto ref = refAt(i);
                    RE::FormID baseF = 0;
                    std::string_view edid = "?";
                    int benchType = -1;  // TESFurniture workbench type, or -1 if not furniture
                    if (ref) {
                        if (auto* base = ref->GetBaseObject()) {
                            baseF = base->GetFormID();
                            if (const char* e = base->GetFormEditorID(); e && e[0]) {
                                edid = e;
                            }
                            if (auto* furn = base->As<RE::TESFurniture>()) {
                                benchType = static_cast<int>(furn->workBenchData.benchType.get());
                            }
                        }
                    }
                    std::string why;
                    const bool ok = allowedWhy(i, &why);
                    logger::info("[cand] {} ({:08X}) [{}] type={} bench={} base={:08X} '{}' {}{}",
                        anm, id, i, typeAt(i), benchType, baseF, edid,
                        ok ? "allowed" : "BLOCKED", ok ? "" : std::format(" ({})", why));
                }
            }
        }

        std::uint32_t result;
        const char* how;

        // 1) Counter gate: an innkeeper takes a bar marker if one is among its candidates.
        std::uint32_t counterIdx = kNone;
        const bool isCounter = Config::EnableCounter() && IsCounterNPC(actor);
        if (isCounter) {
            for (std::uint32_t i = 0; i < count; ++i) {
                if (isCounterMarker(i)) {
                    counterIdx = i;
                    break;
                }
            }
        }

        // "My innkeeper won't work the bar" is the likeliest report there is, and the usual cause is
        // that this inn's counter uses a base form that isn't in CounterMarkers. Say so explicitly --
        // and re-log whenever the found/not-found state flips (i.e. they moved to another inn).
        if (isCounter && Config::LogAtLeast(Config::Level::Debug) && ShouldLogActor(actor)) {
            static std::mutex s_cMtx;
            static std::unordered_map<RE::FormID, bool> s_hadMarker;
            const bool found = counterIdx != kNone;
            std::scoped_lock clk(s_cMtx);
            auto [it, inserted] = s_hadMarker.try_emplace(id, found);
            if (inserted || it->second != found) {
                it->second = found;
                if (found) {
                    RE::FormID baseF = 0;
                    std::string_view edid = "?";
                    if (auto ref = refAt(counterIdx)) {
                        if (auto* base = ref->GetBaseObject()) {
                            baseF = base->GetFormID();
                            if (const char* e = base->GetFormEditorID(); e && e[0]) {
                                edid = e;
                            }
                        }
                    }
                    logger::info("[counter] {} ({:08X}): counter NPC -> marker idx {} (base {:08X} '{}')",
                        actor->GetDisplayFullName(), id, counterIdx, baseF, edid);
                } else {
                    logger::warn("[counter] {} ({:08X}): counter NPC but NO counter marker among {} "
                                 "candidates -> normal sandbox. Add this inn's bar base form to "
                                 "[Counter] CounterMarkers (see the [cand] dump at LogLevel=trace).",
                        actor->GetDisplayFullName(), id, count);
                }
            }
        }

        if (counterIdx != kNone) {
            result = counterIdx;
            how = "counter";
        } else {
            std::scoped_lock lock(g_seatMtx);
            const std::uint32_t committed = (curHandle != 0) ? curHandle : g_chosenSeat[id];
            const std::uint32_t committedIdx = findIdx(committed);

            // 2) Stay put: hold the committed seat (unless it's a now-disallowed crafting station).
            if (Config::HoldSeats() && committedIdx != kNone && allowed(committedIdx)) {
                result = committedIdx;
                how = (curHandle != 0) ? "held" : "steer-back";
            } else {
                // 3) Fresh pick: engine pick if allowed, else first allowed seat (sit/lean/sleep
                //    preferred), else engine pick (never freeze the NPC standing).
                if (enginePick < count && allowed(enginePick)) {
                    result = enginePick;
                } else {
                    std::uint32_t firstAllowed = kNone, firstSeat = kNone;
                    for (std::uint32_t i = 0; i < count; ++i) {
                        if (!allowed(i)) {
                            continue;
                        }
                        if (firstAllowed == kNone) {
                            firstAllowed = i;
                        }
                        const auto t = typeAt(i);
                        if (t == 0 || t == 3 || t == 6 || t == 1) {  // sit / lean / sleep
                            firstSeat = i;
                            break;
                        }
                    }
                    result = (firstSeat != kNone) ? firstSeat
                           : (firstAllowed != kNone) ? firstAllowed
                           : enginePick;
                }
                how = (committedIdx != kNone) ? "blocked-repick" : "fresh";
            }

            if (result < count) {
                g_chosenSeat[id] = handleAt(result);
            } else {
                g_chosenSeat.erase(id);
            }
        }

        // Placement decision, deduped: only logged when the chosen seat actually changes, so a
        // settled NPC produces one line, not one per selector call.
        if (Config::LogAtLeast(Config::Level::Debug) && logThisActor) {
            static std::mutex s_logMtx;
            static std::unordered_map<RE::FormID, std::uint32_t> s_last;
            std::scoped_lock lk(s_logMtx);
            auto it = s_last.find(id);
            if (it == s_last.end() || it->second != result) {
                s_last[id] = result;
                logger::info("[seat] {} ({:08X}): {} -> idx {} (engine {})",
                    actor->GetDisplayFullName(), id, how, result, enginePick);
            }
        }
        return result;
    }

    // ------------------------------------------------------------------------
    //  Debug: per-actor AI package-change logger (opt-in via [Debug] config).
    // ------------------------------------------------------------------------
    using EvalPackageFn = void (*)(RE::Actor*, bool, bool);
    static EvalPackageFn RealEvalPackage = nullptr;

    std::string_view PackageSource(RE::TESPackage* a_pkg)
    {
        if (!a_pkg) {
            return "<none>";
        }
        auto* file = a_pkg->GetFile(0);
        return file ? file->GetFilename() : "<dynamic>";
    }

    // Names the quest driving a package -- the key diagnostic for runtime (FF-prefixed) dialogue
    // packages: the quest's source plugin identifies which mod started the conversation/scene.
    std::string QuestOf(RE::TESPackage* a_pkg)
    {
        auto* quest = a_pkg ? a_pkg->ownerQuest : nullptr;
        if (!quest) {
            return "quest <none>";
        }
        auto* file = quest->GetFile(0);
        return std::format("quest {:08X} '{}' from [{}]", quest->GetFormID(), EditorIDOf(quest),
            file ? file->GetFilename() : std::string_view{ "<dynamic>" });
    }

    struct PkgState
    {
        RE::FormID   pkg = 0;
        std::int32_t proc = -1;
    };

    void EvalPackageHook(RE::Actor* a_actor, bool a_immediate, bool a_resetAI)
    {
        RealEvalPackage(a_actor, a_immediate, a_resetAI);
        if (!a_actor || a_actor->GetFormType() != RE::FormType::ActorCharacter) {
            return;
        }
        if (!ShouldLogActor(a_actor)) {
            return;
        }
        const RE::FormID id = a_actor->GetFormID();
        const bool loaded = a_actor->Is3DLoaded();

        static std::mutex s_mtx;
        static std::unordered_map<RE::FormID, PkgState> s_last;
        std::scoped_lock lock(s_mtx);

        auto it = s_last.find(id);
        if (!loaded) {
            if (it != s_last.end()) {
                s_last.erase(it);
            }
            return;
        }

        auto* aiProc = a_actor->GetActorRuntimeData().currentProcess;
        RE::TESPackage* pkg = aiProc ? aiProc->currentPackage.package : nullptr;
        const PkgState cur{ pkg ? pkg->GetFormID() : 0,
            aiProc ? aiProc->currentPackage.currentProcedureIndex : -1 };
        const auto procType = pkg ? static_cast<std::uint32_t>(pkg->procedureType.get()) : 0xFFFFFFFFu;

        if (it == s_last.end()) {
            logger::info("[pkg] {} ({:08X}) entered: pkg {:08X} '{}' [{}] procType {} procIdx {} {}",
                a_actor->GetDisplayFullName(), id, cur.pkg, EditorIDOf(pkg), PackageSource(pkg), procType, cur.proc,
                QuestOf(pkg));
            s_last.emplace(id, cur);
        } else if (it->second.pkg != cur.pkg || it->second.proc != cur.proc) {
            logger::info("[pkg] {} ({:08X}): pkg {:08X} '{}' [{}] procType {} procIdx {} {} (was pkg {:08X} idx {})",
                a_actor->GetDisplayFullName(), id, cur.pkg, EditorIDOf(pkg), PackageSource(pkg), procType, cur.proc,
                QuestOf(pkg), it->second.pkg, it->second.proc);
            it->second = cur;
        }
    }
}

namespace SIT::Hooks
{
    void Install()
    {
        // Selector: SE FUN_14041e940 / AE FUN_140479230 / VR FUN_14042e490. The VR Address Library
        // lacks SE id 28272, so supply the VR offset directly via VariantID (RE'd from SkyrimVR 1.4.15).
        REL::Relocation<std::uintptr_t> target{ REL::VariantID(28272, 29011, 0x42E490) };
        RealSelector = reinterpret_cast<SelectorFn>(target.address());

        DetourTransactionBegin();
        DetourUpdateThread(::GetCurrentThread());
        DetourAttach(&reinterpret_cast<PVOID&>(RealSelector), reinterpret_cast<PVOID>(&HookSelector));
        const LONG result = DetourTransactionCommit();

        if (result == NO_ERROR) {
            logger::info("[hook] selector          : OK @ {:X}  (stay-put / counter / crafting gate)",
                target.address());
        } else {
            logger::error("[hook] selector          : FAILED (Detours error {}) - the mod will do NOTHING",
                result);
        }
    }

    void InstallPackageLogger()
    {
        REL::Relocation<std::uintptr_t> target{ REL::RelocationID(36407, 37401) };  // Actor::EvaluatePackage
        RealEvalPackage = reinterpret_cast<EvalPackageFn>(target.address());

        DetourTransactionBegin();
        DetourUpdateThread(::GetCurrentThread());
        DetourAttach(&reinterpret_cast<PVOID&>(RealEvalPackage), reinterpret_cast<PVOID>(&EvalPackageHook));
        const LONG result = DetourTransactionCommit();

        if (result == NO_ERROR) {
            logger::info("[hook] package tracer    : OK @ {:X}  (LogLevel = trace)", target.address());
        } else {
            logger::error("[hook] package tracer    : FAILED (Detours error {})", result);
        }
    }
}
