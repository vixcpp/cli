#ifndef VIX_CLI_PROJECT_NATIVE_NATIVE_BUILD_STATE_HPP
#define VIX_CLI_PROJECT_NATIVE_NATIVE_BUILD_STATE_HPP
#include <vix/engine/NativeBuildState.hpp>
namespace vix::cli::project::native
{
  using vix::engine::native::NativeToolchainIdentity;
  using vix::engine::native::NativeBuildStateContext;
  using vix::engine::native::make_native_build_state_context;
  using vix::engine::native::native_build_state_root;
  using vix::engine::native::native_toolchain_identity_cache_path;
  using vix::engine::native::reset_native_build_state_context;
  using vix::engine::native::native_build_context_metadata;
}
#endif
