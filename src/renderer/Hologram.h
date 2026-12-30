// license:GPLv3+

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct AstcTexture;

// Light copy of a table, to show it in the room without running it: its shapes with much less triangles and all its images in a single one, drawn in
// a few calls, and a recording of the level of its lamps and of its score display.
//
// This file does not depend on the player, so that it can be tested alone. See HologramRoom for the recording from the played table and for the display.
class Hologram final
{
public:
   // Same layout as Vertex3D_NoTex2, the normal being used for something else (see vs_hologram.sc)
   struct Vertex
   {
      float x, y, z; // Meters at real size, y is up, z towards the player, the origin being on the floor under the center of the playfield
      float lamp; // Index of the lamp which gives its level
      float light; // Brightness
      float pull; // Moved towards the viewer by this distance in meters, to be drawn over the surface it lies on
      float u, v;
   };

   // How triangles are drawn, in the order of the indices
   enum Pass
   {
      Opaque,
      Cutout, // Either opaque or fully transparent, depending on the image
      Blend, // Transparent, or light which is added
      PassCount
   };

   static constexpr size_t MaxLamps = 128; // See vs_hologram.sc. The first one is always fully lit
   static constexpr unsigned int AtlasSize = 2048;
   static constexpr float SampleRate = 20.f; // Per second

   struct Lamp
   {
      float r = 1.f, g = 1.f, b = 1.f;
      bool additive = false; // Otherwise the level is also the opacity
      std::vector<uint8_t> levels; // For each sample, 255 being the highest one
   };

   struct Display // Score display
   {
      unsigned int width = 0, height = 0, channels = 0; // 1 (level of the dots) or 3 (sRGB)
      std::vector<uint16_t> samples; // Frame shown for each sample
      std::vector<uint8_t> frames;
      std::array<float, 12> corners {}; // Top left, bottom left, bottom right, top right
      bool IsValid() const { return width > 0 && height > 0 && !samples.empty() && !frames.empty(); }
      const uint8_t* GetFrame(const size_t sample) const { return frames.data() + static_cast<size_t>(samples[sample % samples.size()]) * width * height * channels; }
   };

   std::string m_name;
   std::vector<Vertex> m_vertices;
   std::vector<unsigned int> m_indices;
   std::array<unsigned int, PassCount> m_indexCount {};
   std::vector<Lamp> m_lamps;
   size_t m_sampleCount = 0;
   Display m_display;
   std::array<float, 3> m_min {}, m_max {}; // Bounds

   // Images, either raw (sRGB with alpha) or compressed with their mipmaps
   std::vector<uint8_t> m_pixels;
   std::shared_ptr<const AstcTexture> m_compressed;

   bool Save(const std::filesystem::path& path) const;
   static std::shared_ptr<Hologram> Load(const std::filesystem::path& path);
   static std::string LoadName(const std::filesystem::path& path); // Only the name, empty if this is not a hologram

   // Color and opacity of each lamp at a given time, 'values' being an array of 4 floats for each of the MaxLamps
   void GetLamps(double seconds, float brightness, float* values) const;
};

// What is needed to make a hologram. The meshes are read while it is built
struct HologramSource
{
   struct Image
   {
      // Decodes the image as sRGB with alpha, 4 bytes per pixel. 'range' is what the color has to be multiplied by. Returns false if it can't be read
      std::function<bool(std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)> decode;
   };

   struct Part
   {
      std::string name;
      // Mesh (8 floats per vertex: position, normal, texture coordinates), either owned or referenced
      const float* vertices = nullptr;
      size_t vertexCount = 0;
      const unsigned int* indices = nullptr;
      size_t indexCount = 0;
      std::vector<float> ownVertices;
      std::vector<unsigned int> ownIndices;
      std::array<float, 12> world {}; // To the space of the hologram: 3 axis, then translation

      int image = -1; // Only its color otherwise
      float color[3] = { 1.f, 1.f, 1.f }; // Linear
      Hologram::Pass pass = Hologram::Opaque;
      bool additive = false;
      float light = 1.f; // Brightness of a surface facing up
      float shade = 0.f; // Part of the brightness which depends on the direction of the surface
      float detail = 1.f; // Relative resolution of the image
      std::vector<float> levels; // For each sample, or empty if constant
   };

   std::string name;
   std::vector<Image> images;
   std::vector<Part> parts;
   size_t sampleCount = 0;
   Hologram::Display display;
   size_t maxTriangles = 60000;
};

namespace HologramBuilder
{
// Returns null if cancelled or if there is nothing to show. The images are not compressed yet
std::shared_ptr<Hologram> Build(HologramSource& source, const std::atomic<bool>& cancel, std::atomic<float>& progress, std::string& report);
}
