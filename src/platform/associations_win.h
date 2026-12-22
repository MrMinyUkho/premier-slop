#pragma once
#include <windows.h>

#include <string>

namespace ps::platform {
// `root` is HKCU in production and a private hive in tests.
LSTATUS write_associations(HKEY root, const std::wstring& exe);
LSTATUS remove_associations(HKEY root);
}  // namespace ps::platform
