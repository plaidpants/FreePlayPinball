// license:GPLv3+

#include "core/stdafx.h"
#include "ProcessMemory.h"

#ifdef __ANDROID__
#include <dirent.h>
#include <fcntl.h>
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

int ProcessMemory::GetPageTables()
{
   std::ifstream status("/proc/self/status");
   for (std::string line; std::getline(status, line);)
      if (line.starts_with("VmPTE:"))
         return atoi(line.c_str() + 6);
   return 0;
}

// Areas which take the most time to be measured. The system gives the areas one by one when reading less than the size of a description
static std::string GetSlowestAreas()
{
   struct Area
   {
      uint64_t us;
      std::string text;
   };
   std::vector<Area> areas;
   const int file = open("/proc/self/smaps", O_RDONLY | O_CLOEXEC);
   if (file < 0)
      return {};
   std::string header;
   uint64_t us = 0;
   const auto push = [&]()
   {
      if (us >= 300)
      {
         unsigned long long start = 0, end = 0;
         sscanf(header.c_str(), "%llx-%llx", &start, &end);
         const size_t name = header.find_last_of(' ');
         areas.push_back({ us, std::format("{:.1f} ms {} MB {}{}", static_cast<double>(us) * 1e-3, (end - start) >> 20, header.substr(header.find(' ') + 1, 4), name == std::string::npos ? "" : header.substr(name)) });
      }
      us = 0;
   };
   char buffer[513];
   std::string line;
   while (true)
   {
      const uint64_t start = usec();
      const ssize_t n = read(file, buffer, sizeof(buffer) - 1);
      const uint64_t elapsed = usec() - start;
      if (n <= 0)
         break;
      bool isNew = false;
      for (ssize_t i = 0; i < n; i++)
      {
         if (buffer[i] != '\n')
         {
            line += buffer[i];
            continue;
         }
         // First line of an area: address range
         if (const size_t dash = line.find('-'); dash != std::string::npos && dash >= 8 && dash <= 16 && line.find_first_not_of("0123456789abcdef") == dash)
         {
            push();
            header = line;
            us = elapsed;
            isNew = true;
         }
         line.clear();
      }
      if (!isNew)
         us += elapsed;
   }
   push();
   close(file);
   std::ranges::sort(areas, [](const Area& a, const Area& b) { return a.us > b.us; });
   std::string text;
   for (size_t i = 0; i < min(areas.size(), static_cast<size_t>(8)); i++)
      text += (i == 0 ? "" : ", ") + areas[i].text;
   return text;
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
   const int pageTables = GetPageTables();
   const uint64_t start = usec();
   {
      std::ifstream rollup("/proc/self/smaps_rollup");
      for (std::string line; std::getline(rollup, line);) { }
   }
   const double ms = static_cast<double>(usec() - start) * 1e-3;
   return std::format("Process: memory measured in {:.1f} ms, {} areas ({}), {} files ({}), page tables {} kB, slowest areas: {}", ms, nAreas, GetTop(areas, 12), nFiles, GetTop(files, 8), pageTables, GetSlowestAreas());
}

#endif
