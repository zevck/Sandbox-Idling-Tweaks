#pragma once

namespace MusicalChairnt::Hooks
{
    // Installs the core gameplay hooks. Call once from SKSEPlugin_Load.
    void Install();

    // Optional debug hook: logs per-actor AI package changes. Call from
    // kDataLoaded only when Config::LogPackageChanges() is set.
    void InstallPackageLogger();
}
