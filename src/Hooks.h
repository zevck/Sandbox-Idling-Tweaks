#pragma once

namespace SIT::Hooks
{
    // Installs the sandbox selector detour (stay-put + counter + crafting gate). Call once
    // from SKSEPlugin_Load.
    void Install();

    // Optional debug hook: logs per-actor AI package changes. Call from kDataLoaded only when
    // the log level is Trace (it costs a hook on a per-frame path).
    void InstallPackageLogger();

}
