// license:GPLv3+

#pragma once

// Name of an image which could be the picture of the desktop view (or a backglass) of a table which does not say so: the backdrop may have been
// removed or renamed by its author. Kept simple and independent from the table, so that it can be tested alone.
namespace VRBackglassPicture
{

// 0 if the image can not be used, otherwise the higher the better. The name must be lower case.
inline int Score(const std::string &name, const int width, const int height, const bool usedByTheTable)
{
   if (width < 640 || height < 400)
      return 0;
   const float aspect = static_cast<float>(width) / static_cast<float>(height);
   const auto contains = [&name](const std::initializer_list<const char *> words)
   {
      for (const char *const word : words)
         if (name.find(word) != std::string::npos)
            return true;
      return false;
   };
   if (contains({ "mask", "frame", "grill", "bulb", "dark", "env", "hdr", "lut", "normal", "bump" }))
      return 0;
   if (contains({ "backglass", "translite", "backdrop", "desktop" }))
      return aspect >= 1.05f && aspect <= 2.5f ? 3 : 0;
   // An image without any meaningful name: only when it is a wide one which nothing in the table uses
   if (usedByTheTable || width < 1000 || aspect < 1.2f || aspect > 1.9f)
      return 0;
   if (contains({ "room", "sky", "wall", "floor", "carpet", "playfield", "apron", "plastic", "insert", "shadow", "decal", "scratch", "ramp", "light", "flash", "metal", "wood", "ball", "card", "rule",
          "instruction", "cab", "side", "blade", "texture", "uv", "bake", "render", "map", "gi", "vr" }))
      return 0;
   return 1;
}

}
