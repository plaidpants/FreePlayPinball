// license:GPLv3+

#include "core/stdafx.h"
#include "ProcessMemory.h"

#ifdef __ANDROID__
#include <dirent.h>
#include <fstream>
#include <unistd.h>
#include <unordered_map>

namespace
{

std::string GetTop(const std::unordered_map<std::string, int>& counts, const size_t n)
{
   std::vector<std::pair<std::string, int>> sorted(counts.begin(), counts.end());
   std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.second > b.second; });
   std::string text;
   for (size_t i = 0; i < min(n, sorted.size()); i++)
      text += std::format("{}{} {}", i == 0 ? "" : ", ", sorted[i].first, sorted[i].second);
   return text;
}

// Keeps what is common to the entries of the same kind
std::string Simplify(std::string name)
{
   if (const size_t slash = name.rfind('/'); slash != std::string::npos && name.starts_with('/') && !name.starts_with("/dev/"))
   {
      const std::string file = name.substr(slash + 1);
      const size_t dot = file.rfind('.');
      name = file.find(".so") != std::string::npos ? "libraries" : dot != std::string::npos ? '*' + file.substr(dot) : file;
   }
   std::string text;
   for (const char c : name)
      if (c < '0' || c > '9')
         text += c;
   return text.substr(0, 40);
}

}

std::string ProcessMemory::Describe()
{
   std::unordered_map<std::string, int> areas, files;
   int nAreas = 0, nFiles = 0;
   {
      std::ifstream maps("/proc/self/maps");
      for (std::string line; std::getline(maps, line); nAreas++)
      {
         // address perms offset dev inode name
         size_t pos = 0;
         for (int i = 0; i < 5 && pos != std::string::npos; i++)
            pos = line.find(' ', line.find_first_not_of(' ', pos));
         const size_t name = pos == std::string::npos ? pos : line.find_first_not_of(' ', pos);
         areas[name == std::string::npos ? "(no name)" + line.substr(line.find(' '), 5) : Simplify(line.substr(name))]++;
      }
   }
   if (DIR* const dir = opendir("/proc/self/fd"); dir)
   {
      while (const dirent* const entry = readdir(dir))
      {
         if (entry->d_name[0] == '.')
            continue;
         char target[256];
         const ssize_t length = readlink((std::string("/proc/self/fd/") + entry->d_name).c_str(), target, sizeof(target));
         files[length > 0 ? Simplify(std::string(target, length)) : "?"]++;
         nFiles++;
      }
      closedir(dir);
   }
   int pageTables = 0;
   {
      std::ifstream status("/proc/self/status");
      for (std::string line; std::getline(status, line);)
         if (line.starts_with("VmPTE:"))
            pageTables = atoi(line.c_str() + 6);
   }
   const uint64_t start = usec();
   {
      std::ifstream rollup("/proc/self/smaps_rollup");
      for (std::string line; std::getline(rollup, line);) { }
   }
   return std::format("Process: memory measured in {:.1f} ms, {} areas ({}), {} files ({}), page tables {} kB", static_cast<double>(usec() - start) * 1e-3, nAreas, GetTop(areas, 12), nFiles, GetTop(files, 8), pageTables);
}

#endif
