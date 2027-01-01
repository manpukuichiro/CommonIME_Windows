#include "Module.h"

namespace commonime::tsf {

HINSTANCE g_module_instance = nullptr;
std::atomic<long> g_object_count = 0;
std::atomic<long> g_server_lock_count = 0;

}  // namespace commonime::tsf

