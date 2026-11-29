#include "WaterMaskReader.hpp"
#include "CTBException.hpp"
#include "ogr_spatialref.h"
#include "gdalwarper.h"
#include "gdal_alg.h"
#include "cpl_string.h"
#include "ogrsf_frmts.h"
#include "ogr_feature.h"

using namespace ctb;

WaterMaskReader::WaterMaskReader(const std::string &rasterPath, int rasterBand,
                                 const std::string &vectorPath,
                                 const std::string &field, int burnValue):
  mRasterDataset(NULL),
  mVectorDataset(NULL),
  mRasterBand(rasterBand),
  mField(field),
  mBurnValue(burnValue) {
  if (!rasterPath.empty()) {
    mRasterDataset = static_cast<GDALDataset *>(GDALOpen(rasterPath.c_str(), GA_ReadOnly));
  }
  if (!vectorPath.empty()) {
    mVectorDataset = static_cast<GDALDataset *>(GDALOpenEx(
      vectorPath.c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY, NULL, NULL, NULL));
  }
}

WaterMaskReader::~WaterMaskReader() {
  if (mRasterDataset) GDALClose(mRasterDataset);
  if (mVectorDataset) GDALClose(mVectorDataset);
}

bool
WaterMaskReader::enabled() const {
  return mRasterDataset != NULL || mVectorDataset != NULL;
}

std::vector<unsigned char>
WaterMaskReader::read(const Grid &grid, const TileCoordinate &coord) const {
  const unsigned int size = 256 * 256;
  std::vector<unsigned char> mask(size, 0);
  if (!enabled()) return mask;

  GDALDriver *memDriver = GetGDALDriverManager()->GetDriverByName("MEM");
  if (!memDriver) throw CTBException("GDAL MEM driver unavailable");

  GDALDataset *target = memDriver->Create("", 256, 256, 1, GDT_Byte, NULL);
  CRSBounds bounds = grid.tileBounds(coord);
  double geotransform[6] = {
    bounds.getMinX(),
    (bounds.getMaxX() - bounds.getMinX()) / 256.0,
    0.0,
    bounds.getMaxY(),
    0.0,
    -(bounds.getMaxY() - bounds.getMinY()) / 256.0
  };
  target->SetGeoTransform(geotransform);
  OGRSpatialReference srs;
  srs.SetFromUserInput("EPSG:4326");
  char *wkt = NULL;
  srs.exportToWkt(&wkt);
  target->SetProjection(wkt);
  CPLFree(wkt);

  if (mRasterDataset) {
    char *sourceWkt = NULL;
    const char *sourceProjection = mRasterDataset->GetProjectionRef();
    if (sourceProjection && strlen(sourceProjection) > 0) {
      sourceWkt = CPLStrdup(sourceProjection);
    } else {
      OGRSpatialReference unknownSrs;
      unknownSrs.SetFromUserInput("EPSG:4326");
      unknownSrs.exportToWkt(&sourceWkt);
    }

    CPLErr result = GDALReprojectImage(
      mRasterDataset, sourceWkt,
      target, target->GetProjectionRef(),
      GRA_NearestNeighbour, 0.0, 0.0, NULL, NULL, NULL);
    CPLFree(sourceWkt);
    if (result != CE_None) {
      GDALClose(target);
      throw CTBException("Could not reproject raster water mask");
    }
  } else if (mVectorDataset) {
    OGRLayer *layer = mVectorDataset->GetLayer(0);
    if (!layer) {
      GDALClose(target);
      throw CTBException("Water-mask vector dataset has no readable layer");
    }

    OGRSpatialReference targetSrs;
    targetSrs.SetFromUserInput("EPSG:4326");
    const OGRSpatialReference *layerSrs = layer->GetSpatialRef();
    OGRCoordinateTransformation *transform = NULL;
    if (layerSrs && !layerSrs->IsSame(&targetSrs)) {
      transform = OGRCreateCoordinateTransformation(
        const_cast<OGRSpatialReference *>(layerSrs), &targetSrs);
    }

    std::vector<OGRGeometry *> geometries;
    std::vector<double> burnValues;
    int fieldIndex = mField.empty() ? -1 :
      layer->GetLayerDefn()->GetFieldIndex(mField.c_str());
    layer->ResetReading();
    OGRFeature *feature = NULL;
    while ((feature = layer->GetNextFeature()) != NULL) {
      OGRGeometry *geometry = feature->GetGeometryRef();
      if (!geometry) {
        OGRFeature::DestroyFeature(feature);
        continue;
      }
      OGRGeometry *clone = geometry->clone();
      if (transform && clone->transform(transform) != OGRERR_NONE) {
        delete clone;
        OGRFeature::DestroyFeature(feature);
        continue;
      }
      geometries.push_back(clone);
      double burn = static_cast<double>(mBurnValue);
      if (fieldIndex >= 0)
        burn = feature->GetFieldAsDouble(fieldIndex);
      burnValues.push_back(burn);
      OGRFeature::DestroyFeature(feature);
    }
    if (transform) delete transform;

    int bands[1] = {1};
    std::vector<OGRGeometryH> geometryHandles;
    geometryHandles.reserve(geometries.size());
    for (OGRGeometry *geometry : geometries)
      geometryHandles.push_back(geometry);

    CPLErr result = CE_None;
    if (!geometryHandles.empty()) {
      result = GDALRasterizeGeometries(
        target, 1, bands, static_cast<int>(geometryHandles.size()),
        geometryHandles.data(), NULL, NULL, burnValues.data(),
        NULL, NULL, NULL);
    }
    for (OGRGeometry *geometry : geometries) delete geometry;
    if (result != CE_None) {
      GDALClose(target);
      throw CTBException("Could not rasterize vector water mask");
    }
  }

  if (target->GetRasterBand(1)->RasterIO(
        GF_Read, 0, 0, 256, 256, mask.data(), 256, 256,
        GDT_Byte, 0, 0) != CE_None) {
    GDALClose(target);
    throw CTBException("Could not read water mask pixels");
  }
  GDALClose(target);
  return mask;
}
