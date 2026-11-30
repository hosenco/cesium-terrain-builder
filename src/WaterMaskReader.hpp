#ifndef WATERMASKREADER_HPP
#define WATERMASKREADER_HPP

#include <string>
#include <vector>
#include "config.hpp"
#include "gdal_priv.h"
#include "TileCoordinate.hpp"
#include "Grid.hpp"

namespace ctb {
class CTB_DLL WaterMaskReader {
public:
  WaterMaskReader(const std::string &rasterPath, int rasterBand,
                  const std::string &vectorPath, const std::string &field,
                  int burnValue);
  ~WaterMaskReader();
  WaterMaskReader(const WaterMaskReader&) = delete;
  WaterMaskReader& operator=(const WaterMaskReader&) = delete;

  bool enabled() const;
  std::vector<unsigned char> read(const Grid &grid, const TileCoordinate &coord) const;

private:
  GDALDataset *mRasterDataset;
  GDALDataset *mVectorDataset;
  int mRasterBand;
  std::string mField;
  int mBurnValue;
};
}

#endif
