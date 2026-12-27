#pragma once

// PIPE-COMPILE-1 §6. Kept apart from the engine so that whatever makes a
// key (the document, a store) can name the epoch without the engine.
namespace MediaDedup::Adjustments
{
    namespace ChainEngine
    {
        // Part of every render key: the preview cache, the full-size
        // store, lane thumbnails, the revision hash of a saved edit.
        // Raised whenever what a chain does to pixels changes (the
        // working space, a tool's formula, where values are clipped),
        // which makes every stored render stale. 1 was the engine before
        // PIPE-COMPILE-1, which had no epoch.
        constexpr int kEngineEpoch = 2;
        // The name of the working space (DescribeTools, rendering.md).
        constexpr const char *kWorkingSpace = "linear-srgb";
    }
}
