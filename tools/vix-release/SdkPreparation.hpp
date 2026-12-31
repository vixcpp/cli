#ifndef VIX_RELEASE_SDK_PREPARATION_HPP
#define VIX_RELEASE_SDK_PREPARATION_HPP

#include <filesystem>

// Maintainer-only preparation, separate from release signing. Native manifest
// interpretation, execution and input evidence remain owned by Engine.
[[nodiscard]] int prepare_sdk_from_spec(const std::filesystem::path &path);

#endif
