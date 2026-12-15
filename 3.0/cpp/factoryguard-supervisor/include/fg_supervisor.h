#pragma once

namespace factoryguard::supervisor {
inline constexpr const char* kModuleName = "factoryguard-supervisor";
inline constexpr const char* kVersion = "0.1.0";
inline constexpr const char* kSchemaVersion = "2.0";
inline constexpr const char* kSocketName = "factoryguard-supervisor.sock";
inline constexpr int kMaxJsonFrameBytes = 1024 * 1024;
} // namespace factoryguard::supervisor
