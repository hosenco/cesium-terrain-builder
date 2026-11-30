#ifndef ESRICOMPACTCACHEV2WRITER_HPP
#define ESRICOMPACTCACHEV2WRITER_HPP

#include <string>
#include <vector>

#include "config.hpp"
#include "types.hpp"

namespace ctb {
  class EsriCompactCacheV2Writer;
}

class CTB_DLL ctb::EsriCompactCacheV2Writer {
public:
  struct TileWrite {
    i_zoom zoom;
    i_tile x;
    i_tile y;
    std::vector<unsigned char> payload;

    TileWrite(i_zoom tileZoom, i_tile tileX, i_tile tileY,
              const std::vector<unsigned char> &tilePayload):
      zoom(tileZoom), x(tileX), y(tileY), payload(tilePayload) {}
  };

  explicit EsriCompactCacheV2Writer(const std::string &outputDir,
                                    bool useBundleLocks = true);

  bool hasTile(i_zoom zoom, i_tile x, i_tile y) const;
  std::vector<unsigned char> readTile(i_zoom zoom, i_tile x, i_tile y) const;
  bool writeTile(i_zoom zoom, i_tile x, i_tile y,
                 const std::vector<unsigned char> &payload);
  bool writeTiles(const std::vector<TileWrite> &tiles);

private:
  std::string moutputDir;
  bool museBundleLocks;
};

#endif
