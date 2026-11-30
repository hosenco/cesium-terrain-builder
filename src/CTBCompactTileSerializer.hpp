#ifndef CTBCOMPACTTILESERIALIZER_HPP
#define CTBCOMPACTTILESERIALIZER_HPP

#include <string>
#include <vector>

#include "EsriCompactCacheV2Writer.hpp"
#include "MeshSerializer.hpp"
#include "TerrainSerializer.hpp"

namespace ctb {
  class CTBCompactTileSerializer;
}

class CTB_DLL ctb::CTBCompactTileSerializer :
  public ctb::TerrainSerializer,
  public ctb::MeshSerializer {
public:
  CTBCompactTileSerializer(const std::string &outputDir, bool resume,
                           bool useBundleLocks = true);

  virtual void startSerialization();
  virtual bool mustSerializeCoordinate(const ctb::TileCoordinate *coordinate);
  virtual bool serializeTile(const ctb::TerrainTile *tile);
  virtual bool serializeTile(const ctb::MeshTile *tile,
                             bool writeVertexNormals = false);
  bool serializeTerrainTiles(const std::vector<const ctb::TerrainTile *> &tiles);
  bool serializeMeshTiles(const std::vector<const ctb::MeshTile *> &tiles,
                          bool writeVertexNormals = false);
  virtual void endSerialization();
  bool hasTile(const ctb::TileCoordinate *coordinate) const;
  virtual bool ownsCoordinate(const ctb::TileCoordinate *coordinate,
                              int threadIndex, int threadCount) const override;

private:
  EsriCompactCacheV2Writer mwriter;
  bool mresume;
};

#endif
