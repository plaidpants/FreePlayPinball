// license:GPLv3+

#pragma once

#include <cctype>
#include <string>

// Gottlieb System 3 machines (1989-1996) keep their prices in a battery backed memory, which is empty the first time a ROM is started. The ROMs do not
// check it, so coins never give a credit until the factory settings are loaded from the service menu of the machine.
// In the same way, GoldenEye starts with the volume of its music and voices at 0, until it is set with the buttons of the coin door.
namespace FactorySettings
{

enum class Menu
{
   None, // Not one of these machines
   Unknown, // One of them, but the way through its menu has not been checked
   Short, // Super Mario Bros
   Long, // Street Fighter II and later
   Volume // Sega GoldenEye and Apollo 13: volume to set, instead of the coins
};

struct Machine
{
   Menu menu = Menu::None;
   std::string rom;
   bool isNeeded = false; // Known to be needed the first time
};

// 'script' is the script of the table, in lower case
inline Machine Identify(const std::string &script)
{
   Machine machine;
   if (script.find("gts3.vbs") != std::string::npos)
      machine.menu = Menu::Unknown;
   else if (script.find("sega2.vbs") != std::string::npos)
      machine.menu = Menu::Volume;
   else
      return machine;
   const auto isSpace = [&script](const size_t p) { return p < script.length() && (script[p] == ' ' || script[p] == '\t'); };
   for (size_t pos = script.find("cgamename"); pos != std::string::npos; pos = script.find("cgamename", pos + 1))
   {
      // Skip the lines in comment
      const size_t eol = script.find_last_of("\r\n", pos);
      const size_t line = eol == std::string::npos ? 0 : eol + 1;
      if (script.substr(line, pos - line).find('\'') != std::string::npos)
         continue;
      size_t p = pos + 9;
      while (isSpace(p))
         p++;
      if (p >= script.length() || script[p] != '=')
         continue;
      p++;
      while (isSpace(p))
         p++;
      if (p >= script.length() || script[p] != '"')
         continue;
      const size_t start = ++p;
      while (p < script.length() && (std::isalnum(static_cast<unsigned char>(script[p])) || script[p] == '_'))
         p++;
      if (p == start || p >= script.length() || script[p] != '"')
         continue;
      machine.rom = script.substr(start, p - start);
      break;
   }
   if (machine.menu == Menu::Volume)
   {
      machine.isNeeded = machine.rom.starts_with("gldneye");
      return machine;
   }
   if (machine.rom.starts_with("sfight2") || machine.rom.starts_with("stargat"))
      machine.menu = Menu::Long;
   else if (machine.rom.starts_with("smb"))
      machine.menu = Menu::Short;
   machine.isNeeded = machine.menu != Menu::Unknown;
   return machine;
}

}
