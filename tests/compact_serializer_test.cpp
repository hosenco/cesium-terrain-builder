#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include "cpl_vsi.h"
#include "CTBCompactTileSerializer.hpp"
#include "CTBFileTileSerializer.hpp"
#include "CTBOutputStream.hpp"
#include "EsriCompactCacheV2Writer.hpp"
#include "TerrainTile.hpp"
#include "GridIterator.hpp"
#include "zlib.h"

static void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << std::endl;
    std::exit(1);
  }
}

class VectorOutputStream : public ctb::CTBOutputStream {
public:
  virtual uint32_t write(const void *ptr, uint32_t size) {
    const unsigned char *bytes = static_cast<const unsigned char *>(ptr);
    data.insert(data.end(), bytes, bytes + size);
    return size;
  }
  std::vector<unsigned char> data;
};

static std::vector<unsigned char> inflatePayload(
  const std::vector<unsigned char> &compressed) {
  z_stream stream = {};
  require(inflateInit2(&stream, 15 + 16) == Z_OK, "inflateInit2 failed");
  std::vector<unsigned char> output(10000);
  stream.next_in = const_cast<Bytef *>(compressed.data());
  stream.avail_in = static_cast<uInt>(compressed.size());
  stream.next_out = output.data();
  stream.avail_out = static_cast<uInt>(output.size());
  const int result = inflate(&stream, Z_FINISH);
  const size_t written = output.size() - stream.avail_out;
  inflateEnd(&stream);
  require(result == Z_STREAM_END, "Payload is not a complete gzip stream");
  output.resize(written);
  return output;
}

int main(int argc, char **argv) {
  require(argc == 2, "Expected a temporary output directory");
  VSIRmdirRecursive(argv[1]);

  ctb::Grid geodetic(
    65,
    ctb::CRSBounds(-180, -90, 180, 90),
    OGRSpatialReference(),
    2);
  ctb::TileBounds z10Bounds = geodetic.getTileExtent(10);
  require(z10Bounds.getMinX() == 0 && z10Bounds.getMinY() == 0,
          "z10 lower-right boundary must start at tile 0");
  require(z10Bounds.getMaxX() == 2047 && z10Bounds.getMaxY() == 1023,
          "z10 upper boundary must exclude the extra tile at x=2048/y=1024");
  ctb::GridIterator z10Iterator(geodetic, 10, 10);
  require(z10Iterator.getSize() == 2048 * 1024,
          "z10 iterator must contain exactly 2048x1024 tiles");

  ctb::CTBFileTileSerializer fileSerializer(argv[1], false);
  for (int y = 0; y < 512; ++y) {
    for (int x = 0; x < 512; ++x) {
      ctb::TileCoordinate coordinate(10, x, y);
      int owners = 0;
      for (int threadIndex = 0; threadIndex < 8; ++threadIndex) {
        if (fileSerializer.ownsCoordinate(&coordinate, threadIndex, 8))
          ++owners;
      }
      require(owners == 1, "Each file tile coordinate must be owned by exactly one thread");
    }
  }

  ctb::CTBCompactTileSerializer partitionSerializer(argv[1], false);
  const ctb::i_zoom zoom = 10;
  for (int y = 0; y < 512; ++y) {
    for (int x = 0; x < 512; ++x) {
      ctb::TileCoordinate coordinate(zoom, x, y);
      int owners = 0;
      for (int threadIndex = 0; threadIndex < 8; ++threadIndex) {
        if (partitionSerializer.ownsCoordinate(&coordinate, threadIndex, 8))
          ++owners;
      }
      require(owners == 1,
              "Each compact tile coordinate must be assigned to exactly one thread");
      int expectedOwner =
        ((y / 128) + (x / 128)) % 8;
      require(partitionSerializer.ownsCoordinate(&coordinate, expectedOwner, 8),
              "Tile must belong to the expected fixed bundle partition");
    }
  }

  ctb::TerrainTile tile(ctb::TileCoordinate(3, 4, 5));
  ctb::CTBCompactTileSerializer serializer(argv[1], false);
  serializer.startSerialization();
  serializer.serializeTile(&tile);
  serializer.endSerialization();

  ctb::EsriCompactCacheV2Writer writer(argv[1]);
  require(writer.hasTile(3, 4, 5), "Serializer should persist the terrain tile");
  const std::vector<unsigned char> compressed = writer.readTile(3, 4, 5);
  require(compressed.size() >= 2 && compressed[0] == 0x1f && compressed[1] == 0x8b,
          "Serializer payload should be gzip encoded");

  VectorOutputStream raw;
  tile.writeFile(raw);
  require(inflatePayload(compressed) == raw.data,
          "Decompressed compact payload should equal the Terrain bytes");
  return 0;
}
