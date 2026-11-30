#include <cstdlib>
#include <iostream>
#include <type_traits>
#include <vector>

#include "TerrainTile.hpp"
#include "MeshTile.hpp"
#include "CTBOutputStream.hpp"
#include "WaterMaskReader.hpp"

// Cycle 1: WaterMaskReader must not be copyable (double-GDALClose prevention)
static_assert(!std::is_copy_constructible<ctb::WaterMaskReader>::value,
              "WaterMaskReader holds raw GDAL pointers and must not be copy-constructible");
static_assert(!std::is_copy_assignable<ctb::WaterMaskReader>::value,
              "WaterMaskReader holds raw GDAL pointers and must not be copy-assignable");

class VectorOutputStream : public ctb::CTBOutputStream {
public:
  virtual uint32_t write(const void *ptr, uint32_t size) {
    const unsigned char *bytes = static_cast<const unsigned char *>(ptr);
    data.insert(data.end(), bytes, bytes + size);
    return size;
  }
  std::vector<unsigned char> data;
};

static void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << std::endl;
    std::exit(1);
  }
}

int main() {
  require(!ctb::MeshTile::usesUint32Indices(65536),
          "65536 mesh vertices must use 16-bit indices");
  require(ctb::MeshTile::usesUint32Indices(65537),
          "65537 mesh vertices must use 32-bit indices");

  std::vector<unsigned char> mixed(256 * 256, 0);
  mixed[0] = 255;

  ctb::TerrainTile terrain(ctb::TileCoordinate(0, 0, 0));
  terrain.setWaterMask(mixed.data());
  require(terrain.hasWaterMask(), "Terrain should store mixed water mask");

  ctb::MeshTile mesh(ctb::TileCoordinate(0, 0, 0));
  mesh.setWaterMask(mixed.data());
  require(mesh.getWaterMask().size() == 256 * 256,
          "Mesh should store a 65536-byte mixed water mask");

  std::vector<unsigned char> allLand(256 * 256, 0);
  mesh.setWaterMask(allLand.data());
  require(mesh.getWaterMask().size() == 1 && mesh.getWaterMask()[0] == 0,
          "Mesh should use one-byte all-land payload");

  std::vector<unsigned char> allWater(256 * 256, 255);
  mesh.setWaterMask(allWater.data());
  require(mesh.getWaterMask().size() == 1 && mesh.getWaterMask()[0] == 1,
          "Mesh should use one-byte all-water payload");

  ctb::MeshTile serialized(ctb::TileCoordinate(0, 0, 0));
  serialized.setWaterMask(mixed.data());
  serialized.getMesh().vertices.push_back(ctb::CRSVertex(-180.0, -90.0, 10.0));
  serialized.getMesh().vertices.push_back(ctb::CRSVertex(180.0, 90.0, 10.0));
  VectorOutputStream stream;
  serialized.writeFile(stream);

  bool foundExtension = false;
  for (size_t i = 0; i + 5 < stream.data.size(); ++i) {
    if (stream.data[i] == 2) {
      int length = 0;
      for (int b = 0; b < 4; ++b)
        length |= static_cast<int>(stream.data[i + 1 + b]) << (8 * b);
      if (length == 65536) {
        foundExtension = true;
        break;
      }
    }
  }
  require(foundExtension, "Mesh output should frame mixed water mask as extension ID 2");

  // Cycle 2: extension length must be encoded as 4 little-endian bytes.
  // Find extension ID=2 for a 1-byte (all-land) mask and verify byte order.
  ctb::MeshTile singleByte(ctb::TileCoordinate(0, 0, 0));
  std::vector<unsigned char> allLandMask(256 * 256, 0);
  singleByte.setWaterMask(allLandMask.data());
  singleByte.getMesh().vertices.push_back(ctb::CRSVertex(-180.0, -90.0, 10.0));
  singleByte.getMesh().vertices.push_back(ctb::CRSVertex(180.0, 90.0, 10.0));
  VectorOutputStream leStream;
  singleByte.writeFile(leStream);
  bool foundLeExtension = false;
  for (size_t i = 0; i + 5 < leStream.data.size(); ++i) {
    if (leStream.data[i] == 2 &&
        leStream.data[i + 1] == 0x01 && leStream.data[i + 2] == 0x00 &&
        leStream.data[i + 3] == 0x00 && leStream.data[i + 4] == 0x00) {
      foundLeExtension = true;
      break;
    }
  }
  require(foundLeExtension,
          "Water mask extension length must be little-endian (LSB first)");

  return 0;
}
