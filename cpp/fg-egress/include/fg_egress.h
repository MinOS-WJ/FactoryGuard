#pragma once

namespace factoryguard::egress {
inline constexpr const char* kModuleName = "fg-egress";
inline constexpr const char* kVersion = "0.1.0";
inline constexpr const char* kSchemaVersion = "2.0";
inline constexpr const char* kSocketName = "factoryguard-egress.sock";
inline constexpr int kMaxJsonFrameBytes = 1024 * 1024;
} // namespace factoryguard::egress
