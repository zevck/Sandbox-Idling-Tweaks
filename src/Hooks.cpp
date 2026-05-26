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
//        - per tick: refreshes candidate pool on a 3-6h timer, then calls the
//          SELECTOR; if the selected (type, handle) != the current seat it
//          commands the NPC to get up and walk to the new furniture.
//    search/build  SE FUN_1404207f0 / AE FUN_14047aec0  RELOCATION_ID(28280, 29028)
//    SELECTOR      SE FUN_14041e940 / AE FUN_140479230  RELOCATION_ID(28272, 29011)
//        - re-scores every candidate and returns the best index (0xFFFFFFFF=none).
//          The re-scoring is what makes NPCs seat-hop ("musical chairs").
//    filter        SE FUN_14041f360 / AE FUN_140479c00  RELOCATION_ID(28275, 29021)
//        - per-candidate accept/reject (already calls TESObjectREFR::IsAnOwner).
//
//  Hooks are installed with Microsoft Detours: it disassembles the prologue to
//  size the trampoline, so a single inline hook works on every runtime despite
//  their differing SE/AE/VR prologues.
//
//  BGSProcedureSandboxExecState field offsets (identical on SE 1.5.97 & AE 1.6.1170):
// ============================================================================

namespace MusicalChairnt
{
    namespace ExecState
    {
        constexpr std::size_t kCandidateArray = 0x10;  // ptr to candidate entries
        constexpr std::size_t kCandidateCount = 0x20;  // uint32 entry count
        constexpr std::size_t kCurrentType    = 0x3C;  // int32 current target type
        constexpr std::size_t kCurrentHandle  = 0x80;  // ObjectRefHandle (u32) of occupied target

        constexpr std::size_t kEntryStride = 0x10;     // bytes per candidate entry
        constexpr std::size_t kEntryHandle = 0x00;     // ObjectRefHandle (u32) within an entry
    }

    template <class T>
    [[nodiscard]] T read_at(std::uintptr_t a_base, std::size_t a_off) noexcept
    {
        return *reinterpret_cast<T*>(a_base + a_off);
    }

    // ------------------------------------------------------------------------
    //  #1 Musical chairs: wrap the sandbox candidate SELECTOR.
    //
    //  If the NPC already occupies a target that is still in the candidate list,
    //  return that target's index so the orchestrator sees "no change" and the
    //  NPC keeps its seat. First-time selection (no current target) and genuine
    //  re-picks (current seat left the pool / package changed) fall through to
    //  vanilla scoring.
    // ------------------------------------------------------------------------
    using SelectorFn = std::uint32_t (*)(std::uintptr_t a_execState, std::uintptr_t a_actor);
    static SelectorFn RealSelector = nullptr;

    // Throttled diagnostics (selector runs on the hot path, so never log every call).
    static std::atomic<bool> g_firstLogged{ false };

    // Whether the keep-seat rule applies to this NPC.
    //   - Followers / player-teammates: always managed (override; a recruited
    //     server sits with you instead of working).
    //   - Excluded-faction NPCs (inn servers, bards, guards, ...): not managed,
    //     so they sandbox/move freely as their job requires.
    //   - Everyone else (patrons): managed (stay put).
    bool ShouldManage(RE::Actor* a_actor)
    {
        if (!a_actor) {
            return true;
        }
        if (a_actor->IsPlayerTeammate()) {
            return true;  // follower override
        }
        for (auto* faction : Config::ExcludedFactions()) {
            if (faction && a_actor->IsInFaction(faction)) {
                return false;  // working NPC -> let it move
            }
        }
        return true;
    }

    // "Counter" NPCs (innkeepers) may only use the configured counter markers (e.g.
    // CounterBarLeanMarker) - so they work the bar instead of wandering to another lean
    // (pillar), sitting at the bar, or lying on the floor. Followers are exempt.
    bool IsCounterNPC(RE::Actor* a_actor)
    {
        if (!a_actor || a_actor->IsPlayerTeammate()) {
            return false;
        }
        for (auto* faction : Config::CounterFactions()) {
            if (faction && a_actor->IsInFaction(faction)) {
                return true;
            }
        }
        return false;
    }

    // Per-actor "chosen seat": the candidate ObjectRefHandle we last steered this NPC
    // toward. The sandbox ends an NPC's sit activity, they stand (clearing the occupied
    // handle), then the selector re-picks -- typically a *different* seat (= musical
    // chairs). Remembering and re-steering to the chosen seat keeps them at one spot;
    // the "hold while still seated" case is just when the chosen seat == the occupied one.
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
            return enginePick;  // non-actor, or role-excluded (servers etc.) -> vanilla sandbox
        }

        const auto curHandle = read_at<std::uint32_t>(a_execState, ExecState::kCurrentHandle);
        const auto arr = read_at<std::uintptr_t>(a_execState, ExecState::kCandidateArray);
        const auto count = read_at<std::uint32_t>(a_execState, ExecState::kCandidateCount);

        constexpr std::uint32_t kMaxCandidates = 512;
        if (arr == 0 || count == 0 || count > kMaxCandidates) {
            if (count > kMaxCandidates) {  // implausible -> exec-state layout mismatch; fail safe + warn once
                static std::atomic<bool> s_warned{ false };
                if (!s_warned.exchange(true, std::memory_order_relaxed)) {
                    logger::warn("[hook] implausible candidate count ({}) - exec-state offsets likely don't "
                                 "match runtime {}; disabled on this version",
                        count, REL::Module::get().version().string());
                }
            }
            return enginePick;  // no candidate list to steer within
        }

        const auto handleAt = [&](std::uint32_t idx) -> std::uint32_t {
            return read_at<std::uint32_t>(
                arr + static_cast<std::uintptr_t>(idx) * ExecState::kEntryStride, ExecState::kEntryHandle);
        };
        const auto findIdx = [&](std::uint32_t h) -> std::uint32_t {
            if (h != 0) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    if (handleAt(i) == h) {
                        return i;
                    }
                }
            }
            return 0xFFFFFFFFu;
        };

        // One-time diagnostic dump per actor: each candidate's +0x4 type and what it
        // resolves to (ref + base FormID + EditorID), so we can see how the counter vs
        // a pillar-lean is *actually* classified instead of assuming.
        if (Config::LogSeatChecks()) {
            static std::mutex s_dumpMtx;
            static std::unordered_map<RE::FormID, std::uint32_t> s_dumpedCount;
            const RE::FormID aid = actor->GetFormID();
            std::scoped_lock dlk(s_dumpMtx);
            auto& lastCount = s_dumpedCount.try_emplace(aid, 0xFFFFFFFFu).first->second;
            if (lastCount != count) {  // re-dump whenever the candidate list size changes
                lastCount = count;
                const char* anm = actor->GetDisplayFullName();
                for (std::uint32_t i = 0; i < count; ++i) {
                    const auto e = arr + static_cast<std::uintptr_t>(i) * ExecState::kEntryStride;
                    const std::uint32_t t = read_at<std::uint32_t>(e, 0x4);
                    RE::RefHandle rh = read_at<std::uint32_t>(e, ExecState::kEntryHandle);
                    RE::NiPointer<RE::TESObjectREFR> ref;
                    RE::LookupReferenceByHandle(rh, ref);
                    RE::FormID refF = 0, baseF = 0;
                    std::string_view edid = "?";
                    if (ref) {
                        refF = ref->GetFormID();
                        if (auto* base = ref->GetBaseObject()) {
                            baseF = base->GetFormID();
                            const char* e = base->GetFormEditorID();
                            if (e && e[0] != '\0') {
                                edid = e;
                            }
                        }
                    }
                    logger::info("[cand] {} ({:08X}) [{}] type={} ref={:08X} base={:08X} '{}'",
                        anm, aid, i, t, refF, baseF, edid);
                }
            }
        }

        // Counter NPCs (innkeepers) may only use a configured counter marker (e.g.
        // CounterBarLeanMarker) -- identified by the candidate's resolved base form -- so
        // they work the bar, not wander to a pillar-lean or sit/lie elsewhere.
        const bool counterNPC = IsCounterNPC(actor);
        const auto baseFormId = [&](std::uint32_t idx) -> RE::FormID {
            RE::RefHandle rh = read_at<std::uint32_t>(
                arr + static_cast<std::uintptr_t>(idx) * ExecState::kEntryStride, ExecState::kEntryHandle);
            RE::NiPointer<RE::TESObjectREFR> ref;
            RE::LookupReferenceByHandle(rh, ref);
            if (ref) {
                if (auto* base = ref->GetBaseObject()) {
                    return base->GetFormID();
                }
            }
            return 0;
        };
        const auto isCounter = [&](std::uint32_t idx) -> bool {
            if (idx >= count) {
                return false;
            }
            const auto bf = baseFormId(idx);
            for (const auto m : Config::CounterMarkers()) {
                if (m == bf) {
                    return true;
                }
            }
            return false;
        };
        const auto firstCounter = [&]() -> std::uint32_t {
            for (std::uint32_t i = 0; i < count; ++i) {
                if (isCounter(i)) {
                    return i;
                }
            }
            return 0xFFFFFFFFu;
        };

        const RE::FormID id = actor->GetFormID();
        std::uint32_t result;
        int decision;  // 0 adopt-new, 1 stay-seated, 2 steer-back, 3 chosen-seat-gone

        // Counter NPCs (innkeepers) HIGHLY PREFER a counter marker but are not hard-limited to one:
        // if a counter marker is among the candidates we steer them there; if none is available we
        // let them sandbox normally (sit/lean) instead of standing frozen (which is what happened
        // when an inn's counter used a marker form not in CounterMarkers). firstCounter resolves
        // base forms, so compute it once.
        const std::uint32_t fc = counterNPC ? firstCounter() : 0xFFFFFFFFu;
        const bool counterAvail = (fc != 0xFFFFFFFFu);

        {
            std::scoped_lock lock(g_seatMtx);
            // The seat we want this NPC in: the one they currently occupy, else the one
            // we've been steering them toward across this sandbox session.
            const std::uint32_t chosen = (curHandle != 0) ? curHandle : g_chosenSeat[id];
            std::uint32_t chosenIdx = findIdx(chosen);
            // Only pull a counter NPC off a non-counter spot when a counter is actually available;
            // otherwise leave them be (no churn, no freeze).
            if (counterAvail && chosenIdx != 0xFFFFFFFFu && !isCounter(chosenIdx)) {
                chosenIdx = 0xFFFFFFFFu;  // a counter is free -> redirect to it
            }
            if (chosenIdx != 0xFFFFFFFFu) {
                result = chosenIdx;            // stay at / return to the chosen seat
                g_chosenSeat[id] = chosen;
                decision = (curHandle != 0) ? 1 : 2;
            } else {
                // Prefer the counter when one is available; else adopt the engine's normal pick.
                std::uint32_t pick = counterAvail ? fc : enginePick;
                if (pick < count) {
                    g_chosenSeat[id] = handleAt(pick);
                    result = pick;
                } else {
                    g_chosenSeat.erase(id);
                    result = enginePick;  // graceful fallback -- never force a counter NPC to stand
                }
                decision = (chosen != 0) ? 3 : 0;
            }
        }

        // Per-actor diagnostics, logged only when the outcome changes.
        if (Config::LogSeatChecks()) {
            struct SeatRec {
                int           dec;
                std::uint32_t res;
                std::uint32_t eng;
                std::uint32_t cur;
                bool operator==(const SeatRec&) const = default;
            };
            static std::mutex s_logMtx;
            static std::unordered_map<RE::FormID, SeatRec> s_last;
            const SeatRec rec{ decision, result, enginePick, curHandle };
            std::scoped_lock lk(s_logMtx);
            auto it = s_last.find(id);
            if (it == s_last.end() || !(it->second == rec)) {
                s_last[id] = rec;
                const char* nm = actor->GetDisplayFullName();
                switch (decision) {
                case 0:
                    logger::info("[seat] {} ({:08X}): no prior seat -> steering to idx {}", nm, id, result);
                    break;
                case 1:
                    if (enginePick != result) {
                        logger::info("[seat] {} ({:08X}): HELD seated idx {} (engine wanted {})", nm, id, result, enginePick);
                    } else {
                        logger::info("[seat] {} ({:08X}): seated idx {} (engine agreed)", nm, id, result);
                    }
                    break;
                case 2:
                    logger::info("[seat] {} ({:08X}): steering back to seat idx {} (engine wanted {})", nm, id, result, enginePick);
                    break;
                case 3:
                    logger::info("[seat] {} ({:08X}): chosen seat gone -> adopts idx {}", nm, id, result);
                    break;
                }
            }
        }
        return result;
    }

    // #3 rented-room intruder (TODO): detour the per-candidate FILTER to drop
    //    furniture owned by another actor / in player-rented space.
    //    SE FUN_14041f360 / AE FUN_140479c00 -> REL::RelocationID(28275, 29021)

    // ------------------------------------------------------------------------
    //  Debug: per-actor AI package-change logger (opt-in via [Debug] config).
    //  Detours Actor::EvaluatePackage and logs when an actor's current package
    //  FormID changes - useful for untangling AI-overhaul / custom-interior churn.
    // ------------------------------------------------------------------------
    using EvalPackageFn = void (*)(RE::Actor*, bool, bool);
    static EvalPackageFn RealEvalPackage = nullptr;

    std::string_view PackageSource(RE::TESPackage* a_pkg)
    {
        if (!a_pkg) {
            return "<none>";
        }
        auto* file = a_pkg->GetFile(0);
        return file ? file->GetFilename() : "<dynamic>";  // source plugin -> identifies the mod
    }

    // EditorID is only populated when something maintains the EditorID map
    // (po3's Tweaks etc.); otherwise GetFormEditorID() returns "".
    std::string_view EditorIDOf(RE::TESForm* a_form)
    {
        if (!a_form) {
            return "<none>";
        }
        const char* edid = a_form->GetFormEditorID();
        return (edid && edid[0] != '\0') ? std::string_view{ edid } : "<no-edid>";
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
        const RE::FormID id = a_actor->GetFormID();
        const bool loaded = a_actor->Is3DLoaded();

        static std::mutex s_mtx;
        static std::unordered_map<RE::FormID, PkgState> s_last;
        std::scoped_lock lock(s_mtx);

        auto it = s_last.find(id);
        if (!loaded) {
            if (it != s_last.end()) {
                s_last.erase(it);  // forget unloaded actors so re-entering logs fresh
            }
            return;
        }

        // Track the (package, procedureIndex) pair. AI-overhaul packages are often one
        // procedure-tree TESPackage whose FormID never changes while the active procedure
        // (sandbox / travel / patrol) does - so the procedureIndex is the real signal.
        auto* aiProc = a_actor->GetActorRuntimeData().currentProcess;
        RE::TESPackage* pkg = aiProc ? aiProc->currentPackage.package : nullptr;
        const PkgState cur{ pkg ? pkg->GetFormID() : 0,
            aiProc ? aiProc->currentPackage.currentProcedureIndex : -1 };
        const auto procType = pkg ? static_cast<std::uint32_t>(pkg->procedureType.get()) : 0xFFFFFFFFu;

        if (it == s_last.end()) {
            logger::info("[pkg] {} ({:08X}) entered: pkg {:08X} '{}' [{}] procType {} procIdx {}",
                a_actor->GetDisplayFullName(), id, cur.pkg, EditorIDOf(pkg), PackageSource(pkg), procType, cur.proc);
            s_last.emplace(id, cur);
        } else if (it->second.pkg != cur.pkg || it->second.proc != cur.proc) {
            logger::info("[pkg] {} ({:08X}): pkg {:08X} '{}' [{}] procType {} procIdx {} (was pkg {:08X} idx {})",
                a_actor->GetDisplayFullName(), id, cur.pkg, EditorIDOf(pkg), PackageSource(pkg), procType, cur.proc,
                it->second.pkg, it->second.proc);
            it->second = cur;
        }
    }
}

namespace MusicalChairnt::Hooks
{
    void Install()
    {
        // Selector: SE FUN_14041e940 / AE FUN_140479230 / VR FUN_14042e490.
        // The VR Address Library does NOT contain SE id 28272 (this sandbox function was never
        // mapped into it), so the 2-arg RELOCATION_ID hard-fails plugin load on VR. Supply the VR
        // offset directly via VariantID (RE'd from SkyrimVR.exe 1.4.15: 0x14042E490 -> offset 0x42E490).
        REL::Relocation<std::uintptr_t> target{ REL::VariantID(28272, 29011, 0x42E490) };
        RealSelector = reinterpret_cast<SelectorFn>(target.address());

        DetourTransactionBegin();
        DetourUpdateThread(::GetCurrentThread());
        DetourAttach(&reinterpret_cast<PVOID&>(RealSelector), reinterpret_cast<PVOID>(&HookSelector));
        const LONG result = DetourTransactionCommit();

        if (result == NO_ERROR) {
            logger::info("[hook] sandbox selector detoured (keep-current-seat) @ {:X}", target.address());
        } else {
            logger::error("[hook] failed to detour sandbox selector: {}", result);
        }
    }

    void InstallPackageLogger()
    {
        // EvaluatePackage's SE id 36407 is present in the VR Address Library (verified), so the
        // 2-arg RELOCATION_ID resolves on SE/AE/VR alike.
        REL::Relocation<std::uintptr_t> target{ REL::RelocationID(36407, 37401) };  // Actor::EvaluatePackage
        RealEvalPackage = reinterpret_cast<EvalPackageFn>(target.address());

        DetourTransactionBegin();
        DetourUpdateThread(::GetCurrentThread());
        DetourAttach(&reinterpret_cast<PVOID&>(RealEvalPackage), reinterpret_cast<PVOID>(&EvalPackageHook));
        const LONG result = DetourTransactionCommit();

        if (result == NO_ERROR) {
            logger::info("[hook] package-change logger installed @ {:X}", target.address());
        } else {
            logger::error("[hook] failed to install package logger: {}", result);
        }
    }
}
