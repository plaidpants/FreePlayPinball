// license:GPLv3+

#pragma once

#include <string>

// The headset measures the memory of the application every 20 seconds, during which the picture freezes: the time this takes depends on how many memory
// areas the process has, not only on their size. Describes them, to find what grows from a table to the next one. Takes some time: not to be used while playing.
namespace ProcessMemory
{
#ifdef __ANDROID__
std::string Describe();
#else
inline std::string Describe() { return {}; }
#endif
}
