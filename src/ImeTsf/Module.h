#pragma once

#include <Windows.h>

#include <atomic>

namespace commonime::tsf {

extern HINSTANCE g_module_instance;
extern std::atomic<long> g_object_count;
extern std::atomic<long> g_server_lock_count;

}  // namespace commonime::tsf
