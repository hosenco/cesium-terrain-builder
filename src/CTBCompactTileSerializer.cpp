#include "CTBCompactTileSerializer.hpp"

#include <cstring>
#include <vector>

#include "CTBException.hpp"
#include "CTBOutputStream.hpp"
#include "zlib.h"

namespace {
  class GzipMemoryOutputStream : public ctb::CTBOutputStream {
  public:
    GzipMemoryOutputStream() : mstream() {
      std::memset(&mstream, 0, sizeof(mstream));
      if (deflateInit2(&mstream, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                       15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw ctb::CTBException("Could not initialize gzip output");
    }

    ~GzipMemoryOutputStream() {
      deflateEnd(&mstream);
    }

    virtual uint32_t write(const void *ptr, uint32_t size) {
      mstream.next_in = static_cast<Bytef *>(const_cast<void *>(ptr));
      mstream.avail_in = size;
      drain(Z_NO_FLUSH);
      if (mstream.avail_in != 0)
        throw ctb::CTBException("Could not compress terrain payload");
      return size;
    }

    std::vector<unsigned char> finish() {
      int result;
      do {
        result = drain(Z_FINISH);
      } while (result == Z_OK);
      if (result != Z_STREAM_END)
        throw ctb::CTBException("Could not finish terrain gzip payload");
      return mdata;
    }

  private:
    int drain(int flush) {
      unsigned char buffer[16384];
      int result;
      do {
        mstream.next_out = buffer;
        mstream.avail_out = sizeof(buffer);
        result = deflate(&mstream, flush);
        if (result != Z_OK && result != Z_STREAM_END &&
            result != Z_BUF_ERROR)
          throw ctb::CTBException("Could not compress terrain payload");
        const size_t written = sizeof(buffer) - mstream.avail_out;
        mdata.insert(mdata.end(), buffer, buffer + written);
      } while (mstream.avail_out == 0);
      return result;
    }

    z_stream mstream;
    std::vector<unsigned char> mdata;
  };
}

ctb::CTBCompactTileSerializer::CTBCompactTileSerializer(
  const std::string &outputDir, bool resume, bool useBundleLocks) :
  mwriter(outputDir, useBundleLocks), mresume(resume) {}

void ctb::CTBCompactTileSerializer::startSerialization() {}

bool ctb::CTBCompactTileSerializer::mustSerializeCoordinate(
  const ctb::TileCoordinate *coordinate) {
  return !mresume ||
    !mwriter.hasTile(coordinate->zoom, coordinate->x, coordinate->y);
}

bool ctb::CTBCompactTileSerializer::serializeTile(
  const ctb::TerrainTile *tile) {
  GzipMemoryOutputStream output;
  tile->writeFile(output);
  return mwriter.writeTile(tile->zoom, tile->x, tile->y, output.finish());
}

bool ctb::CTBCompactTileSerializer::serializeTile(
  const ctb::MeshTile *tile, bool writeVertexNormals) {
  GzipMemoryOutputStream output;
  tile->writeFile(output, writeVertexNormals);
  return mwriter.writeTile(tile->zoom, tile->x, tile->y, output.finish());
}

bool ctb::CTBCompactTileSerializer::serializeTerrainTiles(
  const std::vector<const ctb::TerrainTile *> &tiles) {
  std::vector<EsriCompactCacheV2Writer::TileWrite> writes;
  writes.reserve(tiles.size());
  for (size_t i = 0; i < tiles.size(); ++i) {
    GzipMemoryOutputStream output;
    tiles[i]->writeFile(output);
    writes.push_back(EsriCompactCacheV2Writer::TileWrite(
      tiles[i]->zoom, tiles[i]->x, tiles[i]->y, output.finish()));
  }
  return mwriter.writeTiles(writes);
}

bool ctb::CTBCompactTileSerializer::serializeMeshTiles(
  const std::vector<const ctb::MeshTile *> &tiles,
  bool writeVertexNormals) {
  std::vector<EsriCompactCacheV2Writer::TileWrite> writes;
  writes.reserve(tiles.size());
  for (size_t i = 0; i < tiles.size(); ++i) {
    GzipMemoryOutputStream output;
    tiles[i]->writeFile(output, writeVertexNormals);
    writes.push_back(EsriCompactCacheV2Writer::TileWrite(
      tiles[i]->zoom, tiles[i]->x, tiles[i]->y, output.finish()));
  }
  return mwriter.writeTiles(writes);
}

void ctb::CTBCompactTileSerializer::endSerialization() {}

bool ctb::CTBCompactTileSerializer::hasTile(
  const ctb::TileCoordinate *coordinate) const {
  return mwriter.hasTile(coordinate->zoom, coordinate->x, coordinate->y);
}

bool ctb::CTBCompactTileSerializer::ownsCoordinate(
  const ctb::TileCoordinate *coordinate,
  int threadIndex, int threadCount) const {
  if (threadCount <= 0 || threadIndex < 0 || threadIndex >= threadCount)
    return false;

  const int bundleRow = coordinate->y / 128;
  const int bundleColumn = coordinate->x / 128;
  const int owner = (bundleRow + bundleColumn) % threadCount;
  return owner == threadIndex;
}
