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
    static std::atomic<std::uint64_t> g_calls{ 0 };
    static std::atomic<std::uint64_t> g_preventedHops{ 0 };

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

    std::uint32_t HookSelector(std::uintptr_t a_execState, std::uintptr_t a_actor)
    {
        auto* actor = reinterpret_cast<RE::Actor*>(a_actor);
        const bool isActor = actor && actor->GetFormType() == RE::FormType::ActorCharacter;

        if (g_calls.fetch_add(1, std::memory_order_relaxed) == 0) {
            logger::info("[hook] selector fired for the first time - hook is live (sample actor: {})",
                isActor ? actor->GetDisplayFullName() : "<non-actor>");
        }

        const std::uint32_t enginePick = RealSelector(a_execState, a_actor);

        if (isActor && !ShouldManage(actor)) {
            return enginePick;  // role-excluded (or its job needs movement) -> vanilla sandbox
        }

        constexpr std::uint32_t kInvalidHandle = 0;  // ObjectRefHandle "none"
        const auto curHandle = read_at<std::uint32_t>(a_execState, ExecState::kCurrentHandle);
        if (curHandle == kInvalidHandle) {
            return enginePick;  // not seated yet -> let the NPC choose
        }

        const auto arr = read_at<std::uintptr_t>(a_execState, ExecState::kCandidateArray);
        const auto count = read_at<std::uint32_t>(a_execState, ExecState::kCandidateCount);
        if (arr == 0) {
            return enginePick;
        }

        for (std::uint32_t i = 0; i < count; ++i) {
            const auto entry = arr + static_cast<std::uintptr_t>(i) * ExecState::kEntryStride;
            if (read_at<std::uint32_t>(entry, ExecState::kEntryHandle) == curHandle) {
                if (enginePick != i) {
                    // The engine wanted a different seat; we kept the current one.
                    const auto n = g_preventedHops.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (n == 1 || (n % 50) == 0) {
                        logger::info("[hook] prevented furniture hop #{} (kept idx {}, engine wanted {})",
                            n, i, enginePick);
                    }
                }
                return i;  // current seat is still valid -> stay put
            }
        }
        return enginePick;  // current seat is gone from the pool -> allow a real re-pick
    }

    // #3 rented-room intruder (TODO): detour the per-candidate FILTER to drop
    //    furniture owned by another actor / in player-rented space.
    //    SE FUN_14041f360 / AE FUN_140479c00 -> REL::RelocationID(28275, 29021)
}

namespace MusicalChairnt::Hooks
{
    void Install()
    {
        // Selector: SE FUN_14041e940 / AE FUN_140479230 (VR resolves via the SE id).
        REL::Relocation<std::uintptr_t> target{ REL::RelocationID(28272, 29011) };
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
}
