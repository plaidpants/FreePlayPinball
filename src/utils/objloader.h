// license:GPLv3+

#pragma once

#include "unordered_dense.h"

#include "math/Mesh.h"
#include "utils/hash.h"

class Material;

class ObjLoader final
{
public:
   // Instead of writing a file, keep the meshes in memory, in the space of the table
   struct CapturedMesh
   {
      string name, material;
      const Material* look = nullptr; // Null when only the name of the material is given
      vector<Vertex3D_NoTex2> vertices;
      vector<unsigned int> indices;
   };
   void SetCapture(vector<CapturedMesh>* const capture) { m_capture = capture; }

   ObjLoader() = default;
   ~ObjLoader()
   {
      if (m_fHandle != nullptr) fclose(m_fHandle);
      if (m_matFile != nullptr) fclose(m_matFile);
      m_verts.clear();
      m_indices.clear();
   }

   bool Load(const string& filename, const MeshUnits units);
   void Save(const string& filename, const string& description, const Mesh& mesh, const MeshUnits units);
   bool ExportStart(const string& filename);
   void ExportEnd()
   {
      fclose(m_fHandle);
      m_fHandle = nullptr;
      fclose(m_matFile);
      m_matFile = nullptr;
   }
   void UpdateFaceOffset(unsigned int numVertices)
   {
      if (m_capture)
      {
         m_captureOffset += numVertices;
         return;
      }
      m_faceIndexOffset += numVertices;
   }
   void WriteObjectName(const string& objname)
   {
      if (m_capture)
      {
         m_capture->emplace_back().name = objname;
         m_captureOffset = 0; // Indices are the ones of each mesh
         return;
      }
      fprintf_s(m_fHandle, "o %s\n", objname.c_str());
   }
   void WriteVertexInfo(const Vertex3D_NoTex2* verts, unsigned int numVerts, const MeshUnits units = MeshUnits::VPUnits);
   void WriteFaceInfo(const vector<WORD>& faces);
   void WriteFaceInfoLong(const vector<unsigned int>& faces);
   void WriteFaceInfoList(const WORD* faces, const unsigned int numIndices);
   void UseTexture(const string& texelName) const
   {
      if (m_capture)
      {
         if (!m_capture->empty())
            m_capture->back().material = texelName;
         return;
      }
      fprintf_s(m_fHandle, "usemtl %s\n", texelName.c_str());
   }
   static bool LoadMaterial(const string& filename, Material* const mat);
   void WriteMaterial(string texelName, string texelFilename, const Material* const mat);

   const vector<Vertex3D_NoTex2>& GetVertices() const
   {
      return m_verts;
   }
   const vector<unsigned int>& GetIndices() const
   {
      return m_indices;
   }

private:
   struct MyPoly
   {
      int vi0, ti0, ni0;
      int vi1, ti1, ni1;
      int vi2, ti2, ni2;
   };

   vector<Vertex3Ds> m_tmpVerts;
   vector<Vertex3Ds> m_tmpNorms;
   vector<Vertex2D> m_tmpTexel;
   ankerl::unordered_dense::set<std::pair<const Vertex3D_NoTex2*, const unsigned int>, Vertex3D_NoTex2IdxHashFunctor, Vertex3D_NoTex2IdxComparator> m_tmpCombined; // only used to find duplicate vertices quickly
   vector<MyPoly> m_tmpFaces;
   vector<Vertex3D_NoTex2> m_verts;
   vector<unsigned int> m_indices;
   unsigned int m_faceIndexOffset = 0;
   vector<CapturedMesh>* m_capture = nullptr;
   unsigned int m_captureOffset = 0;
   template <class Index> void CaptureIndices(const Index* const indices, const size_t count)
   {
      if (!m_capture->empty())
         for (size_t i = 0; i < count; i++)
            m_capture->back().indices.push_back(static_cast<unsigned int>(indices[i]) + m_captureOffset);
   }
   FILE* m_matFile = nullptr;
   FILE* m_fHandle = nullptr;
};
