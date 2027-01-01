// license:GPLv3+

#include "core/stdafx.h"
#include "Hologram.h"
#include "AstcCompressor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <numeric>

#include "meshoptimizer/meshoptimizer.h"

namespace
{

constexpr uint32_t FileMagic = 0x35485046; // FPH5

float ToSRGB(const float v)
{
   const float c = std::clamp(v, 0.f, 1.f);
   return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

struct Writer
{
   std::ofstream file;
   template <typename T> void Value(const T& value) { file.write(reinterpret_cast<const char*>(&value), sizeof(T)); }
   template <typename T> void Array(const T* const data, const size_t count)
   {
      Value(static_cast<uint32_t>(count));
      if (count > 0)
         file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(count * sizeof(T)));
   }
};

struct Reader
{
   std::ifstream file;
   uint64_t size = 0;
   bool ok = true;
   template <typename T> void Value(T& value)
   {
      if (ok && !file.read(reinterpret_cast<char*>(&value), sizeof(T)))
         ok = false;
   }
   template <typename T> void Array(std::vector<T>& data)
   {
      uint32_t count = 0;
      Value(count);
      if (!ok || static_cast<uint64_t>(count) * sizeof(T) > size) // Truncated or damaged file
      {
         ok = false;
         return;
      }
      data.resize(count);
      if (count > 0 && !file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(count * sizeof(T))))
         ok = false;
   }
   void String(std::string& text)
   {
      std::vector<char> data;
      Array(data);
      text.assign(data.begin(), data.end());
   }
   bool Open(const std::filesystem::path& path)
   {
      std::error_code ec;
      size = std::filesystem::file_size(path, ec);
      file.open(path, std::ios::binary);
      uint32_t magic = 0;
      Value(magic);
      return !ec && ok && magic == FileMagic;
   }
};

}

bool Hologram::Save(const std::filesystem::path& path) const
{
   std::filesystem::path temp = path;
   temp += ".tmp";
   {
      Writer writer;
      writer.file.open(temp, std::ios::binary | std::ios::trunc);
      if (!writer.file)
         return false;
      writer.Value(FileMagic);
      writer.Array(m_name.data(), m_name.size());
      writer.Array(m_vertices.data(), m_vertices.size());
      writer.Array(m_indices.data(), m_indices.size());
      for (const auto& runs : m_runs)
         writer.Array(runs.data(), runs.size());
      writer.Array(m_materials.data(), m_materials.size());
      writer.Value(m_pull);
      writer.Value(static_cast<uint32_t>(m_sampleCount));
      writer.Value(static_cast<uint32_t>(m_lamps.size()));
      for (const Lamp& lamp : m_lamps)
      {
         writer.Value(lamp.r);
         writer.Value(lamp.g);
         writer.Value(lamp.b);
         writer.Value(static_cast<uint8_t>((lamp.additive ? 1 : 0) | (lamp.ambient ? 2 : 0)));
         writer.Value(lamp.modulate);
         writer.Value(lamp.opacity);
         writer.Array(lamp.levels.data(), lamp.levels.size());
      }
      writer.Value(m_display.width);
      writer.Value(m_display.height);
      writer.Value(m_display.channels);
      writer.Value(m_display.corners);
      writer.Value(m_display.tint);
      writer.Array(m_display.samples.data(), m_display.samples.size());
      writer.Array(m_display.frames.data(), m_display.frames.size());
      writer.Value(m_min);
      writer.Value(m_max);
      writer.Array(m_pixels.data(), m_pixels.size());
      const bool compressed = m_compressed != nullptr;
      writer.Value(static_cast<uint32_t>(compressed ? m_compressed->m_width : 0));
      writer.Value(static_cast<uint32_t>(compressed ? m_compressed->m_height : 0));
      writer.Value(static_cast<uint32_t>(compressed ? m_compressed->m_mips : 0));
      writer.Array(compressed ? m_compressed->GetData() : nullptr, compressed ? m_compressed->GetDataSize() : 0);
      writer.file.flush();
      if (!writer.file)
         return false;
   }
   std::error_code ec;
   std::filesystem::rename(temp, path, ec);
   return !ec;
}

std::string Hologram::LoadName(const std::filesystem::path& path)
{
   Reader reader;
   std::string name;
   if (!reader.Open(path))
      return {};
   reader.String(name);
   if (!reader.ok)
      return {};
   return std::ranges::all_of(name, [](const char c) { return c == ' ' || c == '\0'; }) ? path.stem().string() : name; // Many tables have no title
}

std::shared_ptr<Hologram> Hologram::Load(const std::filesystem::path& path)
{
   Reader reader;
   if (!reader.Open(path))
      return nullptr;
   auto hologram = std::make_shared<Hologram>();
   reader.String(hologram->m_name);
   reader.Array(hologram->m_vertices);
   reader.Array(hologram->m_indices);
   for (auto& runs : hologram->m_runs)
      reader.Array(runs);
   reader.Array(hologram->m_materials);
   reader.Value(hologram->m_pull);
   uint32_t samples = 0, lamps = 0;
   reader.Value(samples);
   reader.Value(lamps);
   if (!reader.ok || lamps == 0 || lamps > MaxLamps || samples == 0)
      return nullptr;
   hologram->m_sampleCount = samples;
   hologram->m_lamps.resize(lamps);
   for (Lamp& lamp : hologram->m_lamps)
   {
      uint8_t additive = 0;
      reader.Value(lamp.r);
      reader.Value(lamp.g);
      reader.Value(lamp.b);
      reader.Value(additive);
      reader.Value(lamp.modulate);
      reader.Value(lamp.opacity);
      reader.Array(lamp.levels);
      lamp.additive = (additive & 1) != 0;
      lamp.ambient = (additive & 2) != 0;
      if (!lamp.levels.empty() && lamp.levels.size() != samples && lamp.levels.size() != static_cast<size_t>(samples) * 3)
         return nullptr;
   }
   Display& display = hologram->m_display;
   reader.Value(display.width);
   reader.Value(display.height);
   reader.Value(display.channels);
   reader.Value(display.corners);
   reader.Value(display.tint);
   reader.Array(display.samples);
   reader.Array(display.frames);
   reader.Value(hologram->m_min);
   reader.Value(hologram->m_max);
   reader.Array(hologram->m_pixels);
   auto compressed = std::make_shared<AstcTexture>();
   reader.Value(compressed->m_width);
   reader.Value(compressed->m_height);
   reader.Value(compressed->m_mips);
   reader.Array(compressed->m_data);
   if (!compressed->m_data.empty())
      hologram->m_compressed = compressed;
   if (!reader.ok)
      return nullptr;

   // Never trust what will be read by the graphics driver or used as an index
   const size_t frameSize = static_cast<size_t>(display.width) * display.height * display.channels;
   const uint16_t lastFrame = display.samples.empty() ? 0 : *std::ranges::max_element(display.samples);
   if ((display.channels != 0 && display.channels != 1 && display.channels != 3) || display.width > 4096 || display.height > 4096
      || (!display.samples.empty() && (static_cast<size_t>(lastFrame) + 1) * frameSize > display.frames.size()))
      display = Display();
   size_t indexCount = 0;
   for (const auto& runs : hologram->m_runs)
      for (const Run& run : runs)
      {
         indexCount += run.count;
         if (run.pass >= PassCount || run.count % 3 != 0)
            return nullptr;
      }
   if (hologram->m_materials.size() > MaxMaterials)
      return nullptr;
   if (indexCount != hologram->m_indices.size() || hologram->m_vertices.empty()
      || std::ranges::any_of(hologram->m_indices, [&](const unsigned int index) { return index >= hologram->m_vertices.size(); })
      || (hologram->m_compressed == nullptr && hologram->m_pixels.size() != static_cast<size_t>(AtlasSize) * AtlasSize * 4))
      return nullptr;
   return hologram;
}

void Hologram::GetLamps(const double seconds, const float brightness, const float ambient, float* values) const
{
   memset(values, 0, MaxLamps * 4 * sizeof(float));
   const double position = seconds * SampleRate;
   const size_t sample = static_cast<size_t>(position) % m_sampleCount, next = (sample + 1) % m_sampleCount;
   const float blend = static_cast<float>(position - std::floor(position));
   for (size_t i = 0; i < m_lamps.size(); i++)
   {
      const Lamp& lamp = m_lamps[i];
      const size_t channels = lamp.levels.size() / m_sampleCount; // 0, 1 or 3
      float level[3] = { 1.f, 1.f, 1.f };
      for (size_t c = 0; c < 3 && channels > 0; c++)
      {
         const float a = static_cast<float>(lamp.levels[sample * channels + c % channels]) / 255.f, b = static_cast<float>(lamp.levels[next * channels + c % channels]) / 255.f;
         level[c] = a * a * (1.f - blend) + b * b * blend;
      }
      const float scale = brightness * (lamp.ambient ? std::max(ambient, 0.0001f) : 1.f) * (lamp.opacity > 0.f ? lamp.opacity : 1.f); // Not 0, which hides
      values[i * 4 + 0] = level[0] * scale * lamp.r;
      values[i * 4 + 1] = level[1] * scale * lamp.g;
      values[i * 4 + 2] = level[2] * scale * lamp.b;
      values[i * 4 + 3] = lamp.modulate > 0.f ? lamp.modulate : lamp.additive ? 0.f : lamp.opacity > 0.f ? lamp.opacity : std::max({ level[0], level[1], level[2] });
   }
}


///////////////////////////////////////////////////////////////////////////////
//
// Builder

namespace
{

struct Mesh
{
   size_t part = 0; // Index in the source
   std::vector<float> positions; // 3 per vertex
   std::vector<float> normals; // 3 per vertex, average of the merged vertices
   std::vector<float> uvs; // 2 per vertex
   std::vector<float> weights; // 1 per vertex, or empty
   std::vector<unsigned int> indices;
   std::array<std::vector<unsigned int>, Hologram::DetailCount> details; // Use the same vertices
   std::vector<unsigned int> simplified;
   float area = 0.f; // Square meters
   float worldPerUV = 0.f; // Size of the whole image on the part, in meters
   float uvMin[2] = {}, uvMax[2] = {};
   int region = -1;
   int lamp = 0;
   const std::vector<unsigned int>& GetIndices() const { return simplified.empty() ? indices : simplified; }
};

// Area of an image which is used, copied to the common one
struct Region
{
   int image = -1; // Or a plain color
   float color[3] = {};
   float uv[4] = {}; // Area, may be outside of the image which is then repeated
   float width = 0.f, height = 0.f; // Wanted size in pixels, for a density of 1 pixel per meter
   float maxWidth = 0.f, maxHeight = 0.f; // Real resolution
   int x = 0, y = 0, w = 0, h = 0;
   float range = 1.f;
};

void PrepareMesh(const HologramSource::Part& part, Mesh& mesh)
{
   const float* const source = part.vertices ? part.vertices : part.ownVertices.data();
   const size_t sourceCount = part.vertices ? part.vertexCount : part.ownVertices.size() / 8;
   const unsigned int* const indices = part.vertices ? part.indices : part.ownIndices.data();
   const size_t indexCount = (part.vertices ? part.indexCount : part.ownIndices.size()) / 3 * 3;

   // Vertices which only differ by their normal are merged: the ones of baked tables do for each triangle. But the edges of parts which are lit must stay sharp
   struct Key
   {
      float x, y, z, u, v, side;
   };
   std::vector<Key> keys(sourceCount);
   std::vector<unsigned int> valid;
   valid.reserve(indexCount);
   for (size_t i = 0; i < sourceCount; i++)
      keys[i] = { source[i * 8], source[i * 8 + 1], source[i * 8 + 2], source[i * 8 + 6], source[i * 8 + 7], 0.f };
   for (Key& key : keys)
   {
      if (!std::isfinite(key.u) || std::fabs(key.u) > 1000.f)
         key.u = 0.f;
      if (!std::isfinite(key.v) || std::fabs(key.v) > 1000.f)
         key.v = 0.f;
   }
   if (Hologram::HasMaterial(part.pass))
   {
      // Vertices at the same place are split in groups looking in the same direction (within 35 degrees)
      std::vector<unsigned int> place(sourceCount);
      const size_t places = meshopt_generateVertexRemap(place.data(), nullptr, sourceCount, keys.data(), sourceCount, sizeof(Key));
      std::vector<std::vector<std::array<float, 3>>> sides(places);
      for (size_t i = 0; i < sourceCount; i++)
      {
         const float* const n = source + i * 8 + 3;
         const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
         if (!(length > 1e-10f) || !std::isfinite(length))
            continue;
         std::vector<std::array<float, 3>>& known = sides[place[i]];
         const auto it = std::ranges::find_if(known, [&](const std::array<float, 3>& side) { return n[0] * side[0] + n[1] * side[1] + n[2] * side[2] > 0.82f * length; });
         keys[i].side = static_cast<float>(it - known.begin());
         if (it == known.end())
            known.push_back({ n[0] / length, n[1] / length, n[2] / length });
      }
   }
   for (size_t t = 0; t < indexCount; t += 3)
   {
      bool ok = true;
      for (size_t c = 0; c < 3 && ok; c++)
      {
         const unsigned int i = indices[t + c];
         ok = i < sourceCount && std::isfinite(keys[i].x) && std::isfinite(keys[i].y) && std::isfinite(keys[i].z);
      }
      if (ok)
         valid.insert(valid.end(), indices + t, indices + t + 3);
   }
   if (valid.empty())
      return;
   std::vector<unsigned int> remap(sourceCount);
   const size_t count = meshopt_generateVertexRemap(remap.data(), valid.data(), valid.size(), keys.data(), sourceCount, sizeof(Key));
   mesh.indices.resize(valid.size());
   meshopt_remapIndexBuffer(mesh.indices.data(), valid.data(), valid.size(), remap.data());

   const std::array<float, 12>& w = part.world;
   const float determinant = w[0] * (w[4] * w[8] - w[5] * w[7]) - w[1] * (w[3] * w[8] - w[5] * w[6]) + w[2] * (w[3] * w[7] - w[4] * w[6]);
   // Normals of parts which are not scaled the same way on each axis: transposed inverse, given by the cross products of the axis
   const float n[9] = { w[4] * w[8] - w[5] * w[7], w[5] * w[6] - w[3] * w[8], w[3] * w[7] - w[4] * w[6], //
      w[7] * w[2] - w[8] * w[1], w[8] * w[0] - w[6] * w[2], w[6] * w[1] - w[7] * w[0], //
      w[1] * w[5] - w[2] * w[4], w[2] * w[3] - w[0] * w[5], w[0] * w[4] - w[1] * w[3] };
   const float sign = determinant < 0.f ? -1.f : 1.f;
   mesh.positions.assign(count * 3, 0.f);
   mesh.normals.assign(count * 3, 0.f);
   mesh.uvs.assign(count * 2, 0.f);
   const bool hasWeights = !part.weights.empty() && part.weights.size() == sourceCount;
   if (hasWeights)
      mesh.weights.assign(count, 0.f);
   for (size_t i = 0; i < sourceCount; i++)
   {
      const unsigned int to = remap[i];
      if (to == ~0u)
         continue;
      const float* const s = source + i * 8;
      for (int c = 0; c < 3; c++)
      {
         mesh.positions[to * 3 + c] = s[0] * w[c] + s[1] * w[3 + c] + s[2] * w[6 + c] + w[9 + c];
         const float normal = sign * (s[3] * n[c] + s[4] * n[3 + c] + s[5] * n[6 + c]);
         if (std::isfinite(normal))
            mesh.normals[to * 3 + c] += normal;
      }
      if (hasWeights && std::isfinite(part.weights[i]))
         mesh.weights[to] = std::clamp(part.weights[i], 0.f, 1.f);
      mesh.uvs[to * 2] = keys[i].u;
      mesh.uvs[to * 2 + 1] = keys[i].v;
   }
   for (size_t i = 0; i < count; i++)
   {
      float* const v = &mesh.normals[i * 3];
      const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
      if (length > 1e-20f)
         for (int c = 0; c < 3; c++)
            v[c] /= length;
      else
         v[1] = 1.f;
   }

   double area = 0., uvArea = 0.;
   mesh.uvMin[0] = mesh.uvMin[1] = FLT_MAX;
   mesh.uvMax[0] = mesh.uvMax[1] = -FLT_MAX;
   for (size_t t = 0; t < mesh.indices.size(); t += 3)
   {
      const float *p[3], *uv[3];
      for (int c = 0; c < 3; c++)
      {
         p[c] = &mesh.positions[static_cast<size_t>(mesh.indices[t + c]) * 3];
         uv[c] = &mesh.uvs[static_cast<size_t>(mesh.indices[t + c]) * 2];
         for (int a = 0; a < 2; a++)
         {
            mesh.uvMin[a] = std::min(mesh.uvMin[a], uv[c][a]);
            mesh.uvMax[a] = std::max(mesh.uvMax[a], uv[c][a]);
         }
      }
      const float e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] }, e2[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
      const float cross[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
      area += 0.5 * std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
      uvArea += 0.5 * std::fabs((uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[1][1] - uv[0][1]) * (uv[2][0] - uv[0][0]));
   }
   mesh.area = static_cast<float>(area);
   mesh.worldPerUV = uvArea > 1e-10 ? static_cast<float>(std::sqrt(area / uvArea)) : 0.f;
}

// Reduce the number of triangles, moving the surface by at most 'error' meters
void SimplifyMesh(Mesh& mesh, const float error)
{
   const std::vector<unsigned int>& source = mesh.GetIndices(); // Starts from the previous result: much faster than from all the triangles
   if (source.size() < 24 * 3)
      return;
   const size_t vertexCount = mesh.positions.size() / 3;
   const float extent = meshopt_simplifyScale(mesh.positions.data(), vertexCount, 3 * sizeof(float));
   if (!(extent > 0.f) || !std::isfinite(extent))
      return;
   const float weight = std::isfinite(mesh.worldPerUV) ? 0.25f * mesh.worldPerUV / extent : 0.f; // The image may slide a bit more
   std::vector<float> attributes;
   if (!mesh.weights.empty())
   {
      attributes.reserve(vertexCount * 3);
      for (size_t i = 0; i < vertexCount; i++)
         attributes.insert(attributes.end(), { mesh.uvs[i * 2], mesh.uvs[i * 2 + 1], mesh.weights[i] });
   }
   const float weights[3] = { weight, weight, 0.02f / extent }; // Moved by 1 mm when the light changes by 5 %
   const size_t attributeCount = attributes.empty() ? 2 : 3;
   std::vector<unsigned int> result(source.size());
   const size_t count = meshopt_simplifyWithAttributes(result.data(), source.data(), source.size(), mesh.positions.data(), vertexCount, 3 * sizeof(float),
      attributes.empty() ? mesh.uvs.data() : attributes.data(), attributeCount * sizeof(float), weights, attributeCount, nullptr, 0, error, meshopt_SimplifyErrorAbsolute, nullptr);
   if (count == 0 || count >= source.size())
      return;
   result.resize(count);
   mesh.simplified = std::move(result);
}

// Places rectangles sorted by decreasing height in rows
bool Pack(std::vector<Region>& regions, const std::vector<size_t>& order, const float density)
{
   constexpr int size = static_cast<int>(Hologram::AtlasSize), margin = 2;
   int x = 0, y = 0, rowHeight = 0;
   for (const size_t i : order)
   {
      Region& region = regions[i];
      const auto pixels = [&](const float wanted, const float available)
      { return std::clamp(static_cast<int>(std::ceil(std::min(wanted * density, available))), 2, size - 2 * margin); };
      region.w = region.image < 0 ? 4 : pixels(region.width, region.maxWidth);
      region.h = region.image < 0 ? 4 : pixels(region.height, region.maxHeight);
   }
   std::vector<size_t> sorted = order;
   std::ranges::stable_sort(sorted, [&](const size_t a, const size_t b) { return regions[a].h > regions[b].h; });
   for (const size_t i : sorted)
   {
      Region& region = regions[i];
      const int w = region.w + 2 * margin, h = region.h + 2 * margin;
      if (x + w > size)
      {
         x = 0;
         y += rowHeight;
         rowHeight = 0;
      }
      if (y + h > size)
         return false;
      region.x = x + margin;
      region.y = y + margin;
      x += w;
      rowHeight = std::max(rowHeight, h);
   }
   return true;
}

void CopyRegion(const Region& region, const std::vector<uint8_t>& source, const unsigned int width, const unsigned int height, std::vector<uint8_t>& atlas)
{
   constexpr int size = static_cast<int>(Hologram::AtlasSize), margin = 2;
   const float stepX = (region.uv[2] - region.uv[0]) * static_cast<float>(width) / static_cast<float>(region.w);
   const float stepY = (region.uv[3] - region.uv[1]) * static_cast<float>(height) / static_cast<float>(region.h);
   const auto wrap = [](const int v, const unsigned int n)
   {
      const int r = v % static_cast<int>(n);
      return r < 0 ? r + static_cast<int>(n) : r;
   };
   for (int y = 0; y < region.h; y++)
   {
      const float fromY = region.uv[1] * static_cast<float>(height) + static_cast<float>(y) * stepY;
      const int y0 = static_cast<int>(std::floor(fromY)), y1 = std::max(y0 + 1, static_cast<int>(std::ceil(fromY + stepY - 0.01f)));
      const int skipY = std::max(1, (y1 - y0) / 8); // Large images do not need all their pixels to be read
      for (int x = 0; x < region.w; x++)
      {
         const float fromX = region.uv[0] * static_cast<float>(width) + static_cast<float>(x) * stepX;
         const int x0 = static_cast<int>(std::floor(fromX)), x1 = std::max(x0 + 1, static_cast<int>(std::ceil(fromX + stepX - 0.01f)));
         const int skipX = std::max(1, (x1 - x0) / 8);
         unsigned int sum[4] = {}, plain[3] = {}, count = 0;
         for (int sy = y0; sy < y1; sy += skipY)
         {
            const uint8_t* const row = source.data() + static_cast<size_t>(wrap(sy, height)) * width * 4;
            for (int sx = x0; sx < x1; sx += skipX)
            {
               const uint8_t* const p = row + static_cast<size_t>(wrap(sx, width)) * 4;
               for (int c = 0; c < 3; c++)
               {
                  sum[c] += p[c] * p[3];
                  plain[c] += p[c];
               }
               sum[3] += p[3];
               count++;
            }
         }
         uint8_t* const to = atlas.data() + (static_cast<size_t>(region.y + y) * size + region.x + x) * 4;
         for (int c = 0; c < 3; c++)
            to[c] = static_cast<uint8_t>(sum[3] > 0 ? sum[c] / sum[3] : plain[c] / count);
         to[3] = static_cast<uint8_t>(sum[3] / count);
      }
   }
   // Repeat the borders, which are blended with the outside when seen from far away
   for (int y = -margin; y < region.h + margin; y++)
      for (int x = -margin; x < region.w + margin; x++)
         if (x < 0 || y < 0 || x >= region.w || y >= region.h)
         {
            const int fromX = std::clamp(x, 0, region.w - 1), fromY = std::clamp(y, 0, region.h - 1);
            memcpy(atlas.data() + (static_cast<size_t>(region.y + y) * size + region.x + x) * 4, atlas.data() + (static_cast<size_t>(region.y + fromY) * size + region.x + fromX) * 4, 4);
         }
}

}

std::shared_ptr<Hologram> HologramBuilder::Build(HologramSource& source, const std::atomic<bool>& cancel, std::atomic<float>& progress, std::string& report)
{
   auto hologram = std::make_shared<Hologram>();
   hologram->m_name = source.name;
   hologram->m_sampleCount = std::max<size_t>(source.sampleCount, 1);
   hologram->m_display = std::move(source.display);

   // Shapes
   std::vector<Mesh> meshes;
   size_t sourceTriangles = 0;
   for (size_t i = 0; i < source.parts.size(); i++)
   {
      if (cancel)
         return nullptr;
      HologramSource::Part& part = source.parts[i];
      if (!part.levels.empty())
         part.levels.resize(hologram->m_sampleCount, part.levels.back());
      if (part.colors.size() != hologram->m_sampleCount * 3)
         part.colors.clear();
      sourceTriangles += (part.vertices ? part.indexCount : part.ownIndices.size()) / 3;
      // Lamps which are never lit
      if (!part.levels.empty() && *std::ranges::max_element(part.levels) * part.light * std::max({ part.color[0], part.color[1], part.color[2] }) < 0.004f && (part.additive || part.pass == Hologram::Blend || part.pass == Hologram::Alpha))
         continue;
      Mesh mesh;
      mesh.part = i;
      PrepareMesh(part, mesh);
      part.ownVertices = {};
      part.ownIndices = {};
      part.weights = {};
      if (mesh.indices.empty() || !(mesh.area > 0.f))
         continue;
      float low[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, high[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
      for (size_t v = 0; v < mesh.positions.size(); v++)
      {
         low[v % 3] = std::min(low[v % 3], mesh.positions[v]);
         high[v % 3] = std::max(high[v % 3], mesh.positions[v]);
      }
      if (std::max({ high[0] - low[0], high[1] - low[1], high[2] - low[2] }) < 0.006f) // Screws...
         continue;
      SimplifyMesh(mesh, 0.0005f);
      meshes.push_back(std::move(mesh));
      progress = 0.4f * static_cast<float>(i + 1) / static_cast<float>(source.parts.size());
   }
   if (meshes.empty())
      return nullptr;
   const auto countTriangles = [&]() { return std::accumulate(meshes.begin(), meshes.end(), static_cast<size_t>(0), [](const size_t sum, const Mesh& mesh) { return sum + mesh.GetIndices().size() / 3; }); };
   // Each level of detail starts from the previous one. The surface moves by a bit more than the last error, as they add up
   constexpr float maxError[Hologram::DetailCount] = { 0.004f, 0.012f, 0.05f };
   std::array<float, Hologram::DetailCount> errors {};
   std::array<size_t, Hologram::DetailCount> dropped {};
   float error = 0.0005f;
   for (int detail = 0; detail < Hologram::DetailCount; detail++)
   {
      while (countTriangles() > source.maxTriangles[detail] && error * 1.5f < maxError[detail])
      {
         error *= 1.5f;
         for (Mesh& mesh : meshes)
         {
            if (cancel)
               return nullptr;
            SimplifyMesh(mesh, error);
         }
      }
      errors[detail] = error;
      for (Mesh& mesh : meshes)
         mesh.details[detail] = mesh.GetIndices();
      // Still too many: drop the parts which are small for what they cost
      if (size_t total = countTriangles(); total > source.maxTriangles[detail])
      {
         // The values are computed once: the engine is built with approximate math, where computing them again when comparing may give another result.
         // The order would then be inconsistent, which makes std::sort read out of the list
         std::vector<std::pair<float, size_t>> order(meshes.size());
         for (size_t i = 0; i < meshes.size(); i++)
            order[i] = { meshes[i].area * (source.parts[meshes[i].part].additive ? 0.3f : 1.f) / static_cast<float>(std::max<size_t>(meshes[i].GetIndices().size(), 1)), i };
         std::ranges::stable_sort(order, [](const auto& a, const auto& b) { return a.first < b.first; });
         for (const auto& [value, i] : order)
         {
            if (total <= source.maxTriangles[detail])
               break;
            total -= meshes[i].GetIndices().size() / 3;
            meshes[i].details[detail].clear();
            dropped[detail]++;
         }
      }
   }
   std::erase_if(meshes, [](const Mesh& mesh) { return mesh.details[Hologram::Near].empty(); });
   for (int detail = 0; detail < Hologram::DetailCount; detail++)
      hologram->m_pull[detail] = std::min(0.001f + 1.5f * errors[detail], 0.012f); // The surface under a light was not reduced in the same way
   progress = 0.5f;

   // Lamps: parts whose level always changes the same way share one, the difference of brightness being in their vertices
   hologram->m_lamps.emplace_back();
   std::vector<float> partLight(source.parts.size(), 1.f);
   size_t replacedLamps = 0;
   {
      struct Candidate
      {
         Hologram::Lamp lamp;
         float weight = 0.f;
         std::vector<size_t> meshes;
      };
      std::vector<Candidate> candidates;
      std::ranges::stable_sort(meshes, [](const Mesh& a, const Mesh& b) { return a.area > b.area; });
      for (size_t i = 0; i < meshes.size(); i++)
      {
         const HologramSource::Part& part = source.parts[meshes[i].part];
         const bool hasColors = part.colors.size() == hologram->m_sampleCount * 3;
         const float peak = hasColors ? std::max(*std::ranges::max_element(part.colors), 0.0001f) : std::max({ part.color[0], part.color[1], part.color[2], 0.0001f });
         const bool isOpacity = (part.pass == Hologram::Blend || part.pass == Hologram::Alpha) && !part.additive && part.opacity <= 0.f; // Must be kept as it is
         const float maxLevel = part.levels.empty() || isOpacity ? 1.f : std::max(*std::ranges::max_element(part.levels), 0.0001f);
         partLight[meshes[i].part] = part.light * (part.image < 0 && !hasColors ? 1.f : peak) * maxLevel;
         Hologram::Lamp lamp;
         if (part.image >= 0 && !hasColors) // Otherwise the color is in the image
         {
            lamp.r = part.color[0] / peak;
            lamp.g = part.color[1] / peak;
            lamp.b = part.color[2] / peak;
         }
         lamp.additive = part.additive;
         lamp.modulate = part.pass == Hologram::Glow ? std::clamp(part.modulate, 0.0001f, 0.9999f) : 0.f;
         lamp.ambient = part.ambient;
         lamp.opacity = part.opacity;
         const auto encode = [](const float value) { return static_cast<uint8_t>(std::sqrt(std::clamp(value, 0.f, 1.f)) * 255.f + 0.5f); };
         if (hasColors)
         {
            lamp.levels.reserve(part.colors.size());
            for (size_t s = 0; s < part.colors.size(); s++)
               lamp.levels.push_back(encode(part.colors[s] / peak * (part.levels.empty() ? 1.f : part.levels[s / 3] / maxLevel)));
         }
         else if (!part.levels.empty())
         {
            lamp.levels.reserve(part.levels.size());
            for (const float level : part.levels)
               lamp.levels.push_back(encode(level / maxLevel));
            if (*std::ranges::min_element(lamp.levels) > 247)
               lamp.levels.clear(); // Constant
         }
         const auto same = [&lamp](const Hologram::Lamp& other)
         {
            if (std::fabs(lamp.opacity - other.opacity) > 0.02f || lamp.ambient != other.ambient || lamp.additive != other.additive || (lamp.modulate > 0.f) != (other.modulate > 0.f) || std::fabs(lamp.modulate - other.modulate) > 0.05f || lamp.levels.size() != other.levels.size() || std::fabs(lamp.r - other.r) > 0.04f || std::fabs(lamp.g - other.g) > 0.04f || std::fabs(lamp.b - other.b) > 0.04f)
               return false;
            for (size_t s = 0; s < lamp.levels.size(); s++)
               if (std::abs(static_cast<int>(lamp.levels[s]) - static_cast<int>(other.levels[s])) > 12)
                  return false;
            return true;
         };
         if (same(hologram->m_lamps[0]))
            continue; // Always lit
         const auto it = std::ranges::find_if(candidates, [&](const Candidate& candidate) { return same(candidate.lamp); });
         const bool isNew = it == candidates.end();
         Candidate& candidate = isNew ? candidates.emplace_back() : *it;
         if (isNew)
            candidate.lamp = std::move(lamp);
         candidate.meshes.push_back(i);
         candidate.weight += meshes[i].area * partLight[meshes[i].part];
      }
      std::ranges::stable_sort(candidates, [](const Candidate& a, const Candidate& b) { return a.weight > b.weight; });
      for (const Candidate& candidate : candidates)
      {
         int lamp;
         if (hologram->m_lamps.size() < Hologram::MaxLamps)
         {
            lamp = static_cast<int>(hologram->m_lamps.size());
            hologram->m_lamps.push_back(candidate.lamp);
         }
         else
         {
            // No room left: use the closest one of the same kind
            lamp = 0;
            replacedLamps++;
            float best = FLT_MAX;
            for (size_t l = 0; l < hologram->m_lamps.size(); l++)
            {
               const Hologram::Lamp& other = hologram->m_lamps[l];
               if (other.additive != candidate.lamp.additive || other.ambient != candidate.lamp.ambient || std::fabs(other.opacity - candidate.lamp.opacity) > 0.25f || (other.modulate > 0.f) != (candidate.lamp.modulate > 0.f))
                  continue;
               float distance = 0.f, total = 0.f; // Relative to the light they give: otherwise, a lamp which is always off would be a good match for one which flashes a few times
               for (size_t s = 0; s < hologram->m_sampleCount; s++)
               {
                  const size_t channelsA = candidate.lamp.levels.size() / hologram->m_sampleCount, channelsB = other.levels.size() / hologram->m_sampleCount;
                  for (size_t c = 0; c < 3; c++)
                  {
                     const float a = channelsA == 0 ? 1.f : static_cast<float>(candidate.lamp.levels[s * channelsA + c % channelsA]) / 255.f, b = channelsB == 0 ? 1.f : static_cast<float>(other.levels[s * channelsB + c % channelsB]) / 255.f;
                     distance += std::fabs(a - b);
                     total += a + b;
                  }
               }
               distance = 2.f * distance / std::max(total, 0.001f) + std::fabs(candidate.lamp.r - other.r) + std::fabs(candidate.lamp.g - other.g) + std::fabs(candidate.lamp.b - other.b);
               if (distance < best)
               {
                  best = distance;
                  lamp = static_cast<int>(l);
               }
            }
            if (lamp == 0 && (candidate.lamp.additive || candidate.lamp.opacity > 0.f))
               lamp = -1;
         }
         for (const size_t i : candidate.meshes)
            meshes[i].lamp = lamp;
      }
      std::erase_if(meshes, [](const Mesh& mesh) { return mesh.lamp < 0; });
   }

   // Images
   std::vector<Region> regions;
   for (Mesh& mesh : meshes)
   {
      const HologramSource::Part& part = source.parts[mesh.part];
      const bool repeated = mesh.uvMax[0] - mesh.uvMin[0] > 4.f || mesh.uvMax[1] - mesh.uvMin[1] > 4.f;
      const float detail = part.detail * (part.additive ? 0.5f : 1.f);
      if (part.image < 0)
      {
         const auto it = std::ranges::find_if(regions, [&](const Region& r)
            { return r.image < 0 && std::fabs(r.color[0] - part.color[0]) < 0.004f && std::fabs(r.color[1] - part.color[1]) < 0.004f && std::fabs(r.color[2] - part.color[2]) < 0.004f; });
         mesh.region = static_cast<int>(it - regions.begin());
         if (mesh.region == static_cast<int>(regions.size()))
         {
            Region& region = regions.emplace_back();
            std::copy_n(part.color, 3, region.color);
         }
         continue;
      }
      Region wanted;
      wanted.image = part.image;
      for (int a = 0; a < 2; a++)
      {
         // Bring the coordinates back in the image when they are simply shifted
         const float shift = std::floor(mesh.uvMin[a] + 0.01f);
         if (shift != 0.f && std::fabs(shift) < 900.f)
         {
            for (size_t v = a; v < mesh.uvs.size(); v += 2)
               mesh.uvs[v] -= shift;
            mesh.uvMin[a] -= shift;
            mesh.uvMax[a] -= shift;
         }
         wanted.uv[a] = mesh.uvMin[a];
         wanted.uv[2 + a] = std::max(mesh.uvMax[a], mesh.uvMin[a] + 1e-4f);
         if (repeated) // Too many times: whole image, stretched
         {
            wanted.uv[a] = 0.f;
            wanted.uv[2 + a] = 1.f;
         }
      }
      const float scale = std::max(mesh.worldPerUV, 0.001f) * detail;
      wanted.width = (wanted.uv[2] - wanted.uv[0]) * scale;
      wanted.height = (wanted.uv[3] - wanted.uv[1]) * scale;
      const auto area = [](const Region& r) { return (r.uv[2] - r.uv[0]) * (r.uv[3] - r.uv[1]); };
      int target = -1;
      Region merged;
      for (size_t r = 0; r < regions.size() && target < 0; r++)
      {
         if (regions[r].image != wanted.image)
            continue;
         merged = wanted;
         for (int a = 0; a < 2; a++)
         {
            merged.uv[a] = std::min(wanted.uv[a], regions[r].uv[a]);
            merged.uv[2 + a] = std::max(wanted.uv[2 + a], regions[r].uv[2 + a]);
         }
         if (area(merged) < 1.1f * std::max(area(wanted), area(regions[r])) || area(merged) < 0.9f * (area(wanted) + area(regions[r])))
            target = static_cast<int>(r);
      }
      if (target >= 0)
      {
         Region& region = regions[target];
         const float density[2] = { std::max(wanted.width / (wanted.uv[2] - wanted.uv[0]), region.width / (region.uv[2] - region.uv[0])),
            std::max(wanted.height / (wanted.uv[3] - wanted.uv[1]), region.height / (region.uv[3] - region.uv[1])) };
         std::copy_n(merged.uv, 4, region.uv);
         region.width = density[0] * (region.uv[2] - region.uv[0]);
         region.height = density[1] * (region.uv[3] - region.uv[1]);
         mesh.region = target;
      }
      else
      {
         mesh.region = static_cast<int>(regions.size());
         regions.push_back(wanted);
      }
   }
   // The resolution is not known before decoding: assume that it is enough, the images being reduced
   for (Region& region : regions)
   {
      const unsigned int maxSize = region.image < 0 ? 0 : source.images[region.image].maxSize;
      region.maxWidth = maxSize == 0 ? 1.0e6f : static_cast<float>(maxSize) * (region.uv[2] - region.uv[0]);
      region.maxHeight = maxSize == 0 ? 1.0e6f : static_cast<float>(maxSize) * (region.uv[3] - region.uv[1]);
   }
   std::vector<size_t> order(regions.size());
   std::iota(order.begin(), order.end(), 0);
   float low = 0.f, high = 8000.f; // Pixels per meter
   for (int i = 0; i < 20; i++)
   {
      const float middle = 0.5f * (low + high);
      (Pack(regions, order, middle) ? low : high) = middle;
   }
   if (!Pack(regions, order, low))
      return nullptr; // Thousands of images
   hologram->m_pixels.assign(static_cast<size_t>(Hologram::AtlasSize) * Hologram::AtlasSize * 4, 0);
   size_t unreadable = 0;
   {
      std::map<int, std::vector<size_t>> byImage;
      for (size_t i = 0; i < regions.size(); i++)
         byImage[regions[i].image].push_back(i);
      size_t done = 0;
      for (const auto& [image, list] : byImage)
      {
         if (cancel)
            return nullptr;
         std::vector<uint8_t> pixels;
         unsigned int width = 0, height = 0;
         float range = 1.f;
         const bool decoded = image >= 0 && image < static_cast<int>(source.images.size()) && source.images[image].decode && source.images[image].decode(pixels, width, height, range) && width > 0 && height > 0
            && pixels.size() == static_cast<size_t>(width) * height * 4;
         if (image >= 0 && !decoded)
            unreadable++;
         for (const size_t i : list)
         {
            Region& region = regions[i];
            if (decoded)
            {
               region.range = range;
               CopyRegion(region, pixels, width, height, hologram->m_pixels);
            }
            else
            {
               const std::vector<uint8_t> plain = { static_cast<uint8_t>(ToSRGB(image < 0 ? region.color[0] : 0.2f) * 255.f + 0.5f), static_cast<uint8_t>(ToSRGB(image < 0 ? region.color[1] : 0.2f) * 255.f + 0.5f),
                  static_cast<uint8_t>(ToSRGB(image < 0 ? region.color[2] : 0.2f) * 255.f + 0.5f), 255 };
               Region fill = region;
               fill.uv[0] = fill.uv[1] = 0.f;
               fill.uv[2] = fill.uv[3] = 1.f;
               CopyRegion(fill, plain, 1, 1, hologram->m_pixels);
            }
         }
         progress = 0.5f + 0.5f * static_cast<float>(++done) / static_cast<float>(byImage.size());
      }
   }

   // Final mesh
   std::ranges::fill(hologram->m_min, FLT_MAX);
   std::ranges::fill(hologram->m_max, -FLT_MAX);
   std::vector<std::vector<unsigned int>> remaps(meshes.size());
   std::vector<float> partMaterial(source.parts.size(), 0.f);
   for (const Mesh& mesh : meshes)
   {
      const HologramSource::Part& part = source.parts[mesh.part];
      if (!Hologram::HasMaterial(part.pass))
         continue;
      const auto difference = [&part](const Hologram::Material& other)
      {
         float sum = 0.f;
         for (size_t i = 0; i < part.material.size(); i++)
            sum += i == 3 ? 0.f : std::fabs(part.material[i] - other[i]) * (i == 7 ? 10.f : 100.f);
         const float unlit = std::floor(part.material[3]), otherUnlit = std::floor(other[3]);
         return sum + 10.f * std::fabs((part.material[3] - unlit) - (other[3] - otherUnlit)) + 0.1f * std::fabs(unlit - otherUnlit);
      };
      auto& materials = hologram->m_materials;
      const auto closest = std::ranges::min_element(materials, {}, difference);
      if (materials.size() < Hologram::MaxMaterials && (closest == materials.end() || difference(*closest) > 0.1f))
      {
         partMaterial[mesh.part] = static_cast<float>(materials.size());
         materials.push_back(part.material);
      }
      else
         partMaterial[mesh.part] = static_cast<float>(closest - materials.begin());
   }
   // Transparent parts must be drawn in order when one is seen through the other. The areas they cover are the ones seen by somebody standing around
   constexpr size_t EyeCount = 3;
   constexpr float eyes[EyeCount][3] = { { 0.f, 1.65f, 1.1f }, { -1.f, 1.6f, 0.9f }, { 1.f, 1.6f, 0.9f } };
   using Area = std::array<float, 4>; // Center, then half size
   std::vector<std::array<Area, EyeCount>> areas(meshes.size());
   for (size_t m = 0; m < meshes.size(); m++)
   {
      if (source.parts[meshes[m].part].pass < Hologram::Alpha)
         continue;
      const std::vector<float>& positions = meshes[m].positions;
      for (size_t eye = 0; eye < EyeCount; eye++)
      {
         // Looking down at the middle of the machine
         const float forward[3] = { -eyes[eye][0], 1.f - eyes[eye][1], -eyes[eye][2] };
         const float length = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
         const float f[3] = { forward[0] / length, forward[1] / length, forward[2] / length };
         const float side = std::sqrt(f[0] * f[0] + f[2] * f[2]);
         const float r[3] = { -f[2] / side, 0.f, f[0] / side }, u[3] = { r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0] };
         float low[2] = { FLT_MAX, FLT_MAX }, high[2] = { -FLT_MAX, -FLT_MAX };
         for (size_t i = 0; i + 2 < positions.size(); i += 3)
         {
            const float p[3] = { positions[i] - eyes[eye][0], positions[i + 1] - eyes[eye][1], positions[i + 2] - eyes[eye][2] };
            const float depth = std::max(p[0] * f[0] + p[1] * f[1] + p[2] * f[2], 0.1f);
            const float xy[2] = { (p[0] * r[0] + p[1] * r[1] + p[2] * r[2]) / depth, (p[0] * u[0] + p[1] * u[1] + p[2] * u[2]) / depth };
            for (int a = 0; a < 2; a++)
            {
               low[a] = std::min(low[a], xy[a]);
               high[a] = std::max(high[a], xy[a]);
            }
         }
         areas[m][eye] = { 0.5f * (low[0] + high[0]), 0.5f * (low[1] + high[1]), 0.5f * (high[0] - low[0]), 0.5f * (high[1] - low[1]) };
      }
   }
   std::array<float, Hologram::DetailCount> exactness {};
   for (int detail = 0; detail < Hologram::DetailCount; detail++)
   {
   // What is drawn together. Transparent parts which do not overlap are grouped. When there are still too many calls, overlaps are ignored, starting with the ones of the borders
   struct Group
   {
      int pass;
      std::vector<size_t> meshes;
   };
   std::vector<Group> groups;
   constexpr size_t maxGroups[Hologram::DetailCount] = { 64, 48, 20 };
   std::vector<std::pair<float, size_t>> sorted;
   for (size_t m = 0; m < meshes.size(); m++)
      if (const HologramSource::Part& part = source.parts[meshes[m].part]; part.pass >= Hologram::Alpha && !meshes[m].details[detail].empty())
         sorted.emplace_back(std::isfinite(part.order) ? part.order : 0.f, m);
   std::ranges::stable_sort(sorted, [](const auto& a, const auto& b) { return a.first > b.first; });
   for (int step = 0;; step++)
   {
      const size_t eyeCount = step == 0 ? EyeCount : 1;
      const float scale = step <= 1 ? 1.f : step > 24 ? 0.f : std::pow(0.85f, static_cast<float>(step - 1));
      exactness[detail] = step == 0 ? 1.f : 0.9f * scale;
      groups.clear();
      for (const int pass : { Hologram::Opaque, Hologram::Lit, Hologram::Cutout })
      {
         Group& group = groups.emplace_back(pass);
         for (size_t m = 0; m < meshes.size(); m++)
            if (source.parts[meshes[m].part].pass == pass && !meshes[m].details[detail].empty())
               group.meshes.push_back(m);
         // Preserve VPX depth-bias ordering for overlapping coplanar opaque meshes (later indices win Z_LESSEQUAL)
         std::ranges::stable_sort(group.meshes, [&](const size_t a, const size_t b)
         {
            const float oa = source.parts[meshes[a].part].order;
            const float ob = source.parts[meshes[b].part].order;
            return (std::isfinite(oa) ? oa : 0.f) > (std::isfinite(ob) ? ob : 0.f);
         });
      }
      const size_t first = groups.size();
      std::vector<size_t> groupOf(sorted.size());
      for (size_t i = 0; i < sorted.size(); i++)
      {
         const size_t m = sorted[i].second;
         const int pass = source.parts[meshes[m].part].pass;
         // The first group which is not before what is under this part
         size_t group = first;
         for (size_t j = 0; j < i; j++)
         {
            const size_t other = sorted[j].second;
            const size_t needed = groupOf[j] + (source.parts[meshes[other].part].pass == pass ? 0 : 1); // The order is kept inside of a group
            if (needed <= group)
               continue;
            bool overlap = false;
            for (size_t eye = 0; eye < eyeCount && !overlap; eye++)
            {
               const Area &p = areas[m][eye], &q = areas[other][eye];
               overlap = std::fabs(p[0] - q[0]) < scale * (p[2] + q[2]) && std::fabs(p[1] - q[1]) < scale * (p[3] + q[3]);
            }
            if (overlap)
               group = needed;
         }
         while (group < groups.size() && groups[group].pass != pass)
            group++;
         if (group == groups.size())
            groups.emplace_back(pass);
         groups[group].meshes.push_back(m);
         groupOf[i] = group;
      }
      std::erase_if(groups, [](const Group& group) { return group.meshes.empty(); });
      if (groups.size() <= maxGroups[detail] || scale <= 0.f)
         break;
   }
   for (const Group& group : groups)
   {
      const size_t firstIndex = hologram->m_indices.size();
      for (const size_t m : group.meshes)
      {
         const Mesh& mesh = meshes[m];
         const HologramSource::Part& part = source.parts[mesh.part];
         const Region& region = regions[mesh.region];
         const std::vector<unsigned int>& indices = mesh.details[detail];
         std::vector<unsigned int>& remap = remaps[m];
         if (remap.empty())
            remap.assign(mesh.positions.size() / 3, ~0u);
         for (const unsigned int index : indices)
         {
            if (remap[index] == ~0u)
            {
               remap[index] = static_cast<unsigned int>(hologram->m_vertices.size());
               const float* const p = &mesh.positions[static_cast<size_t>(index) * 3];
               Hologram::Vertex& vertex = hologram->m_vertices.emplace_back();
               vertex.x = p[0];
               vertex.y = p[1];
               vertex.z = p[2];
               vertex.lamp = static_cast<float>(mesh.lamp);
               vertex.light = partLight[mesh.part] * region.range * (1.f - part.shade * 0.5f * (1.f - std::clamp(mesh.normals[static_cast<size_t>(index) * 3 + 1], -1.f, 1.f)));
               if (!mesh.weights.empty())
                  vertex.light *= mesh.weights[index];
               // Lit tubes are often in the walls of a ramp: they must not go through it now that both were reduced
               vertex.pull = part.additive || (part.pass == Hologram::Opaque && !part.levels.empty() && partLight[mesh.part] > 1.3f) ? 1.f : 0.f;
               if (Hologram::HasMaterial(part.pass))
               {
                  // Octahedral encoding, 12 bits for each axis: exact in a float
                  const float* const n = &mesh.normals[static_cast<size_t>(index) * 3];
                  const float sum = std::max(std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]), 1e-6f);
                  float o[2] = { n[0] / sum, n[1] / sum };
                  if (n[2] < 0.f)
                  {
                     const float folded[2] = { (1.f - std::fabs(o[1])) * (o[0] < 0.f ? -1.f : 1.f), (1.f - std::fabs(o[0])) * (o[1] < 0.f ? -1.f : 1.f) };
                     o[0] = folded[0];
                     o[1] = folded[1];
                  }
                  const auto quantize = [](const float v) { return std::floor(std::clamp(v * 0.5f + 0.5f, 0.f, 1.f) * 4095.f + 0.5f); };
                  vertex.pull = quantize(o[0]) + 4096.f * quantize(o[1]);
                  vertex.light = partMaterial[mesh.part] + std::min(partLight[mesh.part] * region.range / 256.f, 0.9999f);
               }
               if (region.image < 0)
               {
                  vertex.u = (static_cast<float>(region.x) + 0.5f * static_cast<float>(region.w)) / static_cast<float>(Hologram::AtlasSize);
                  vertex.v = (static_cast<float>(region.y) + 0.5f * static_cast<float>(region.h)) / static_cast<float>(Hologram::AtlasSize);
               }
               else
               {
                  const float u = std::clamp((mesh.uvs[static_cast<size_t>(index) * 2] - region.uv[0]) / (region.uv[2] - region.uv[0]), 0.f, 1.f);
                  const float v = std::clamp((mesh.uvs[static_cast<size_t>(index) * 2 + 1] - region.uv[1]) / (region.uv[3] - region.uv[1]), 0.f, 1.f);
                  vertex.u = (static_cast<float>(region.x) + u * static_cast<float>(region.w)) / static_cast<float>(Hologram::AtlasSize);
                  vertex.v = (static_cast<float>(region.y) + v * static_cast<float>(region.h)) / static_cast<float>(Hologram::AtlasSize);
               }
               for (int a = 0; a < 3; a++)
               {
                  hologram->m_min[a] = std::min(hologram->m_min[a], p[a]);
                  hologram->m_max[a] = std::max(hologram->m_max[a], p[a]);
               }
            }
            hologram->m_indices.push_back(remap[index]);
         }
      }
      const size_t count = hologram->m_indices.size() - firstIndex;
      hologram->m_runs[detail].push_back({ static_cast<uint32_t>(group.pass), static_cast<uint32_t>(count) });
      if (count > 0 && group.pass < Hologram::Alpha) // The order of transparent triangles is kept
      {
         std::vector<unsigned int> optimized(count);
         meshopt_optimizeVertexCache(optimized.data(), hologram->m_indices.data() + firstIndex, count, hologram->m_vertices.size());
         std::ranges::copy(optimized, hologram->m_indices.begin() + static_cast<std::ptrdiff_t>(firstIndex));
      }
   }
   }
   {
      // Vertices in the order they are used
      std::vector<unsigned int> remap(hologram->m_vertices.size());
      const size_t used = meshopt_optimizeVertexFetchRemap(remap.data(), hologram->m_indices.data(), hologram->m_indices.size(), hologram->m_vertices.size());
      meshopt_remapIndexBuffer(hologram->m_indices.data(), hologram->m_indices.data(), hologram->m_indices.size(), remap.data());
      meshopt_remapVertexBuffer(hologram->m_vertices.data(), hologram->m_vertices.data(), hologram->m_vertices.size(), sizeof(Hologram::Vertex), remap.data());
      hologram->m_vertices.resize(used);
   }
   progress = 1.f;
   std::array<size_t, Hologram::PassCount> nearCount {};
   for (const Hologram::Run& run : hologram->m_runs[Hologram::Near])
      nearCount[run.pass] += run.count;
   report = std::format("{} k triangles -> {} / {} / {} k (first: {} k solid, {} k lit, {} k cut out, {} k transparent, {} k glow, {} k light; {} / {} / {} calls, order {:.2f} / {:.2f} / {:.2f}, {} materials), {} k vertices, error {:.1f} / {:.1f} / {:.1f} mm, {} parts kept, {} / {} / {} dropped, {} lamps ({} replaced), {} images in {} areas at {:.0f} pixels per meter, {} not readable, {} samples",
      sourceTriangles / 1000, hologram->GetTriangleCount(Hologram::Near) / 1000, hologram->GetTriangleCount(Hologram::Medium) / 1000, hologram->GetTriangleCount(Hologram::Far) / 1000, nearCount[0] / 3000, nearCount[1] / 3000, nearCount[2] / 3000,
      nearCount[3] / 3000, nearCount[4] / 3000, nearCount[5] / 3000, hologram->m_runs[0].size(), hologram->m_runs[1].size(), hologram->m_runs[2].size(), exactness[0], exactness[1], exactness[2], hologram->m_materials.size(), hologram->m_vertices.size() / 1000, 1000.f * errors[0], 1000.f * errors[1], 1000.f * errors[2], meshes.size(), dropped[0], dropped[1], dropped[2], hologram->m_lamps.size() - 1, replacedLamps, source.images.size(), regions.size(), low, unreadable,
      hologram->m_sampleCount);
   return hologram;
}
