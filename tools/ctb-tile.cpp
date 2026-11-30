/*******************************************************************************
 * Copyright 2014 GeoData <geodata@soton.ac.uk>
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not
 * use this file except in compliance with the License.  You may obtain a copy
 * of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *******************************************************************************/

/**
 * @file ctb-tile.cpp
 * @brief Convert a GDAL raster to a tile format
 *
 * This tool takes a GDAL raster and by default converts it to gzip compressed
 * terrain tiles which are written to an output directory on the filesystem.
 *
 * In the case of a multiband raster, only the first band is used to create the
 * terrain heights.  No water mask is currently set and all tiles are flagged
 * as being 'all land'.
 *
 * It is recommended that the input raster is in the EPSG 4326 spatial
 * reference system. If this is not the case then the tiles will be reprojected
 * to EPSG 4326 as required by the terrain tile format.
 *
 * Using the `--output-format` flag this tool can also be used to create tiles
 * in other raster formats that are supported by GDAL.
 */

#include <iostream>
#include <memory>
#include <sstream>
#include <string.h>             // for strcmp
#include <stdlib.h>             // for atoi
#include <thread>
#include <mutex>
#include <future>
#include <cmath>
#include <algorithm>
#include <unordered_map>

#include "cpl_multiproc.h"      // for CPLGetNumCPUs
#include "cpl_vsi.h"            // for virtual filesystem
#include "gdal_priv.h"
#include "ogrsf_frmts.h"
#include "commander.hpp"        // for cli parsing
#include "concat.hpp"

#include "GlobalMercator.hpp"
#include "RasterIterator.hpp"
#include "TerrainIterator.hpp"
#include "MeshIterator.hpp"
#include "GDALDatasetReader.hpp"
#include "WaterMaskReader.hpp"
#include "CTBFileTileSerializer.hpp"
#include "CTBCompactTileSerializer.hpp"

using namespace std;
using namespace ctb;

#ifdef _WIN32
static const char *osDirSep = "\\";
#else
static const char *osDirSep = "/";
#endif

/// Handle the terrain build CLI options
class TerrainBuild : public Command {
public:
  TerrainBuild(const char *name, const char *version) :
    Command(name, version),
    outputDir("."),
    outputFormat("Terrain"),
    outputStorage("directory"),
    profile("geodetic"),
    waterMaskDataset(NULL),
    waterMaskBand(1),
    waterMaskBandProvided(false),
    waterMaskVector(NULL),
    waterMaskField(NULL),
    waterMaskFieldProvided(false),
    waterMaskBurnValue(255),
    waterMaskBurnValueProvided(false),
    strictHeightValidation(false),
    threadCount(-1),
    tileSize(0),
    startZoom(-1),
    endZoom(-1),
    verbosity(1),
    resume(false),
    meshQualityFactor(1.0),
    metadata(false),
    cesiumFriendly(false),
    vertexNormals(false)
  {}

  void
  check() const {
    switch(command->argc) {
    case 1:
      return;
    case 0:
      cerr << "  Error: The gdal datasource must be specified" << endl;
      break;
    default:
      cerr << "  Error: Only one command line argument must be specified" << endl;
      break;
    }

    help();                   // print help and exit
  }

  static void
  setOutputDir(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->outputDir = command->arg;
  }

  static void
  setOutputFormat(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->outputFormat = command->arg;
  }

  static void
  setOutputStorage(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->outputStorage = command->arg;
  }

  static void
  setProfile(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->profile = command->arg;
  }

  static void
  setWaterMaskDataset(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->waterMaskDataset = command->arg;
  }

  static void
  setWaterMaskBand(command_t *command) {
    TerrainBuild *self = static_cast<TerrainBuild *>(Command::self(command));
    self->waterMaskBand = atoi(command->arg);
    self->waterMaskBandProvided = true;
  }

  static void
  setWaterMaskVector(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->waterMaskVector = command->arg;
  }

  static void
  setWaterMaskField(command_t *command) {
    TerrainBuild *self = static_cast<TerrainBuild *>(Command::self(command));
    self->waterMaskField = command->arg;
    self->waterMaskFieldProvided = true;
  }

  static void
  setWaterMaskBurnValue(command_t *command) {
    TerrainBuild *self = static_cast<TerrainBuild *>(Command::self(command));
    self->waterMaskBurnValue = atoi(command->arg);
    self->waterMaskBurnValueProvided = true;
  }

  static void
  setStrictHeightValidation(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->strictHeightValidation = true;
  }

  static void
  setThreadCount(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->threadCount = atoi(command->arg);
  }

  static void
  setTileSize(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->tileSize = atoi(command->arg);
  }

  static void
  setStartZoom(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->startZoom = atoi(command->arg);
  }

  static void
  setEndZoom(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->endZoom = atoi(command->arg);
  }

  static void
  setQuiet(command_t *command) {
    --(static_cast<TerrainBuild *>(Command::self(command))->verbosity);
  }

  static void
  setVerbose(command_t *command) {
    ++(static_cast<TerrainBuild *>(Command::self(command))->verbosity);
  }

  static void
  setResume(command_t* command) {
    static_cast<TerrainBuild *>(Command::self(command))->resume = true;
  }

  static void
  setResampleAlg(command_t *command) {
    GDALResampleAlg eResampleAlg;

    if (strcmp(command->arg, "nearest") == 0)
      eResampleAlg = GRA_NearestNeighbour;
    else if (strcmp(command->arg, "bilinear") == 0)
      eResampleAlg = GRA_Bilinear;
    else if (strcmp(command->arg, "cubic") == 0)
      eResampleAlg = GRA_Cubic;
    else if (strcmp(command->arg, "cubicspline") == 0)
      eResampleAlg = GRA_CubicSpline;
    else if (strcmp(command->arg, "lanczos") == 0)
      eResampleAlg = GRA_Lanczos;
    else if (strcmp(command->arg, "average") == 0)
      eResampleAlg = GRA_Average;
    else if (strcmp(command->arg, "mode") == 0)
      eResampleAlg = GRA_Mode;
    else if (strcmp(command->arg, "max") == 0)
      eResampleAlg = GRA_Max;
    else if (strcmp(command->arg, "min") == 0)
      eResampleAlg = GRA_Min;
    else if (strcmp(command->arg, "med") == 0)
      eResampleAlg = GRA_Med;
    else if (strcmp(command->arg, "q1") == 0)
      eResampleAlg = GRA_Q1;
    else if (strcmp(command->arg, "q3") == 0)
      eResampleAlg = GRA_Q3;
    else {
      cerr << "Error: Unknown resampling algorithm: " << command->arg << endl;
      static_cast<TerrainBuild *>(Command::self(command))->help(); // exit
    }

    static_cast<TerrainBuild *>(Command::self(command))->tilerOptions.resampleAlg = eResampleAlg;
  }

  static void
  addCreationOption(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->creationOptions.AddString(command->arg);
  }

  static void
  setErrorThreshold(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->tilerOptions.errorThreshold = atof(command->arg);
  }

  static void
  setWarpMemory(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->tilerOptions.warpMemoryLimit = atof(command->arg);
  }

  const char *
  getInputFilename() const {
    return  (command->argc == 1) ? command->argv[0] : NULL;
  }

  static void
    setMeshQualityFactor(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->meshQualityFactor = atof(command->arg);
  }

  static void
    setMetadata(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->metadata = true;
  }

  static void
    setCesiumFriendly(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->cesiumFriendly = true;
  }

  static void
    setVertexNormals(command_t *command) {
    static_cast<TerrainBuild *>(Command::self(command))->vertexNormals = true;
  }

  const char *outputDir,
    *outputFormat,
    *outputStorage,
    *profile,
    *waterMaskDataset,
    *waterMaskVector,
    *waterMaskField;

  int waterMaskBand;
  bool waterMaskBandProvided;
  bool waterMaskFieldProvided;
  int waterMaskBurnValue;
  bool waterMaskBurnValueProvided;
  bool strictHeightValidation;

  int threadCount,
    tileSize,
    startZoom,
    endZoom,
    verbosity;

  bool resume;

  CPLStringList creationOptions;
  TilerOptions tilerOptions;

  double meshQualityFactor;
  bool metadata;
  bool cesiumFriendly;
  bool vertexNormals;
};

struct TileSerializers {
  GDALSerializer *gdal;
  TerrainSerializer *terrain;
  MeshSerializer *mesh;

  TileSerializers() : gdal(NULL), terrain(NULL), mesh(NULL) {}
};

struct BundleCoordinates {
  std::vector<TileCoordinate> coordinates;
};

static unsigned long long
bundleKey(const TileCoordinate &coordinate) {
  const unsigned long long zoom =
    static_cast<unsigned long long>(coordinate.zoom) & 0xffffULL;
  const unsigned long long bundleRow =
    (static_cast<unsigned long long>(coordinate.y) / 128ULL) & 0xffffffULL;
  const unsigned long long bundleColumn =
    (static_cast<unsigned long long>(coordinate.x) / 128ULL) & 0xffffffULL;
  return (zoom << 48) | (bundleRow << 24) | bundleColumn;
}

template<typename TIterator>
static std::vector<BundleCoordinates>
collectBundleCoordinates(TIterator &iter) {
  std::vector<BundleCoordinates> bundles;
  std::unordered_map<unsigned long long, size_t> bundleIndexes;

  while (!iter.exhausted()) {
    const TileCoordinate *coordinate = iter.GridIterator::operator*();
    const unsigned long long key = bundleKey(*coordinate);
    std::unordered_map<unsigned long long, size_t>::iterator found =
      bundleIndexes.find(key);
    size_t index;
    if (found == bundleIndexes.end()) {
      index = bundles.size();
      bundleIndexes[key] = index;
      bundles.push_back(BundleCoordinates());
    } else {
      index = found->second;
    }

    bundles[index].coordinates.push_back(*coordinate);
    ++iter;
  }
  return bundles;
}

static std::vector<std::vector<TileCoordinate> >
planCompactTileTasks(const char *inputFilename, TerrainBuild *command,
                     Grid *grid, int threadCount) {
  std::vector<std::vector<TileCoordinate> > tasks;
  if (threadCount <= 1 || command->metadata) {
    return tasks;
  }
  if (strcmp(command->outputStorage, "compact") != 0) {
    return tasks;
  }
  if (strcmp(command->outputFormat, "Terrain") != 0 &&
      strcmp(command->outputFormat, "Mesh") != 0) {
    return tasks;
  }
  tasks.resize(threadCount);

  GDALDataset *poDataset = (GDALDataset *) GDALOpen(inputFilename, GA_ReadOnly);
  if (poDataset == NULL) {
    throw CTBException("Could not open GDAL dataset for task planning");
  }

  try {
    const i_zoom startZoom =
      (command->startZoom < 0) ? RasterTiler(poDataset, *grid,
        command->tilerOptions).maxZoomLevel() : command->startZoom;
    const i_zoom endZoom = (command->endZoom < 0) ? 0 : command->endZoom;

    std::vector<BundleCoordinates> bundles;
    if (strcmp(command->outputFormat, "Terrain") == 0) {
      const TerrainTiler tiler(poDataset, *grid, command->tilerOptions);
      TerrainIterator iter(tiler, startZoom, endZoom);
      bundles = collectBundleCoordinates(iter);
    } else {
      const MeshTiler tiler(poDataset, *grid, command->tilerOptions,
                            command->meshQualityFactor);
      MeshIterator iter(tiler, startZoom, endZoom);
      bundles = collectBundleCoordinates(iter);
    }

    std::vector<size_t> bundleOrder(bundles.size());
    for (size_t i = 0; i < bundles.size(); ++i) {
      bundleOrder[i] = i;
    }
    std::sort(bundleOrder.begin(), bundleOrder.end(),
      [&bundles](size_t left, size_t right) {
        return bundles[left].coordinates.size() > bundles[right].coordinates.size();
      });

    std::vector<size_t> threadLoad(threadCount, 0);
    for (size_t i = 0; i < bundleOrder.size(); ++i) {
      size_t targetThread = 0;
      for (size_t t = 1; t < threadLoad.size(); ++t) {
        if (threadLoad[t] < threadLoad[targetThread]) {
          targetThread = t;
        }
      }

      std::vector<TileCoordinate> &threadTasks = tasks[targetThread];
      const std::vector<TileCoordinate> &bundleTasks =
        bundles[bundleOrder[i]].coordinates;
      threadTasks.insert(threadTasks.end(), bundleTasks.begin(), bundleTasks.end());
      threadLoad[targetThread] += bundleTasks.size();
    }
  } catch (...) {
    GDALClose(poDataset);
    throw;
  }

  GDALClose(poDataset);
  return tasks;
}

/**
 * Increment a TilerIterator whilst cooperating between threads
 *
 * This function maintains an global index on an iterator and when called
 * ensures the iterator is incremented to point to the next global index.  This
 * can therefore be called with different tiler iterators by different threads
 * to ensure all tiles are iterated over consecutively.  It assumes individual
 * tile iterators point to the same source GDAL dataset.
 */
static int globalIteratorIndex = 0; // keep track of where we are globally
template<typename T> int
incrementIterator(T &iter, int currentIndex) {
  static mutex mutex;        // ensure iterations occur serially between threads

  lock_guard<std::mutex> lock(mutex);

  while (currentIndex < globalIteratorIndex) {
    ++iter;
    ++currentIndex;
  }
  ++globalIteratorIndex;

  return currentIndex;
}

/// Get a handle on the total number of tiles to be created
static int iteratorSize = 0;    // the total number of tiles
template<typename T> void
setIteratorSize(T &iter) {
  static mutex mutex;

  lock_guard<std::mutex> lock(mutex);

  if (iteratorSize == 0) {
    iteratorSize = iter.getSize();
  }
}

/// A thread safe wrapper around `GDALTermProgress`
static int
CPL_STDCALL termProgress(double dfComplete, const char *pszMessage, void *pProgressArg) {
  static mutex mutex;          // GDALTermProgress isn't thread safe, so lock it
  int status;

  lock_guard<std::mutex> lock(mutex);
  status = GDALTermProgress(dfComplete, pszMessage, pProgressArg);

  return status;
}

/// In a thread safe manner describe the file just created
static int
CPL_STDCALL verboseProgress(double dfComplete, const char *pszMessage, void *pProgressArg) {
  stringstream stream;
  stream << "[" << (int) (dfComplete*100) << "%] " << pszMessage << endl;
  cout << stream.str();

  return TRUE;
}

// Default to outputting using the GDAL progress meter
static GDALProgressFunc progressFunc = termProgress;

/// Output the progress of the tiling operation
int
showProgress(int currentIndex, string filename) {
  stringstream stream;
  stream << "created " << filename << " in thread " << this_thread::get_id();
  string message = stream.str();

  return progressFunc(currentIndex / (double) iteratorSize, message.c_str(), NULL);
}
int
showProgress(int currentIndex) {
  return progressFunc(currentIndex / (double) iteratorSize, NULL, NULL);
}

static bool
fileExists(const std::string& filename) {
  VSIStatBufL statbuf;
  return VSIStatExL(filename.c_str(), &statbuf, VSI_STAT_EXISTS_FLAG) == 0;
}

static int
validateWaterMaskOptions(const TerrainBuild &command) {
  const bool hasRasterMask =
    command.waterMaskDataset != NULL && strlen(command.waterMaskDataset) > 0;
  const bool hasVectorMask =
    command.waterMaskVector != NULL && strlen(command.waterMaskVector) > 0;

  if (hasRasterMask && hasVectorMask) {
    cerr << "Error: --water-mask-dataset and --water-mask-vector are mutually exclusive" << endl;
    return 1;
  }
  if (command.waterMaskBandProvided && !hasRasterMask) {
    cerr << "Error: --water-mask-band requires --water-mask-dataset" << endl;
    return 1;
  }
  if (command.waterMaskFieldProvided && !hasVectorMask) {
    cerr << "Error: --water-mask-field requires --water-mask-vector" << endl;
    return 1;
  }
  if (command.waterMaskBurnValueProvided && !hasVectorMask) {
    cerr << "Error: --water-mask-burn-value requires --water-mask-vector" << endl;
    return 1;
  }
  if (hasRasterMask && command.waterMaskBand < 1) {
    cerr << "Error: --water-mask-band must be >= 1" << endl;
    return 1;
  }
  if (hasVectorMask &&
      (command.waterMaskBurnValue < 0 || command.waterMaskBurnValue > 255)) {
    cerr << "Error: --water-mask-burn-value must be between 0 and 255" << endl;
    return 1;
  }

  if (hasRasterMask) {
    GDALDataset *waterMaskDataset = static_cast<GDALDataset *>(
      GDALOpenEx(command.waterMaskDataset, GDAL_OF_RASTER | GDAL_OF_READONLY,
                 NULL, NULL, NULL));
    if (!waterMaskDataset) {
      cerr << "Error: could not open water-mask dataset: "
           << command.waterMaskDataset << endl;
      return 1;
    }
    if (command.waterMaskBand > waterMaskDataset->GetRasterCount()) {
      cerr << "Error: --water-mask-band " << command.waterMaskBand
           << " exceeds raster band count " << waterMaskDataset->GetRasterCount()
           << " for " << command.waterMaskDataset << endl;
      GDALClose(waterMaskDataset);
      return 1;
    }
    GDALClose(waterMaskDataset);
  }

  if (hasVectorMask) {
    GDALDataset *waterMaskVectorDataset = static_cast<GDALDataset *>(
      GDALOpenEx(command.waterMaskVector, GDAL_OF_VECTOR | GDAL_OF_READONLY,
                 NULL, NULL, NULL));
    if (!waterMaskVectorDataset) {
      cerr << "Error: could not open water-mask vector dataset: "
           << command.waterMaskVector << endl;
      return 1;
    }
    OGRLayer *layer = waterMaskVectorDataset->GetLayer(0);
    if (!layer) {
      cerr << "Error: water-mask vector dataset has no readable layers: "
           << command.waterMaskVector << endl;
      GDALClose(waterMaskVectorDataset);
      return 1;
    }
    if (command.waterMaskFieldProvided) {
      OGRFeatureDefn *layerDefn = layer->GetLayerDefn();
      if (!layerDefn || layerDefn->GetFieldIndex(command.waterMaskField) < 0) {
        cerr << "Error: --water-mask-field '" << command.waterMaskField
             << "' was not found in the first vector layer" << endl;
        GDALClose(waterMaskVectorDataset);
        return 1;
      }
    }
    GDALClose(waterMaskVectorDataset);
  }

  return 0;
}

static bool
fileCopy(const std::string& sourceFilename, const std::string& targetFilename) {
  FILE *fp_s = VSIFOpen(sourceFilename.c_str(), "rb");
  if (!fp_s) return false;
  FILE *fp_t = VSIFOpen(targetFilename.c_str(), "wb");
  if (!fp_t) return false;

  VSIFSeek(fp_s, 0, SEEK_END);
  long fileSize = VSIFTell(fp_s);

  if (fileSize > 0)
  {
    VSIFSeek(fp_s, 0, SEEK_SET);

    void* buffer = VSIMalloc(fileSize);
    VSIFRead(buffer, 1, fileSize, fp_s);
    VSIFWrite(buffer, 1, fileSize, fp_t);
    VSIFree(buffer);
  }
  VSIFClose(fp_t);
  VSIFClose(fp_s);

  return fileSize > 0;
}

/// Handle the terrain metadata
class TerrainMetadata {
public:
  TerrainMetadata() {
  }

  // Defines the valid tile indexes of a level in a Tileset
  struct LevelInfo {
  public:
    LevelInfo() {
      startX = startY = std::numeric_limits<int>::max();
      finalX = finalY = std::numeric_limits<int>::min();
    }
    int startX, startY;
    int finalX, finalY;

    inline void add(const TileCoordinate *coordinate) {
      startX = std::min(startX, (int)coordinate->x);
      startY = std::min(startY, (int)coordinate->y);
      finalX = std::max(finalX, (int)coordinate->x);
      finalY = std::max(finalY, (int)coordinate->y);
    }
    inline void add(const LevelInfo &level) {
      startX = std::min(startX, level.startX);
      startY = std::min(startY, level.startY);
      finalX = std::max(finalX, level.finalX);
      finalY = std::max(finalY, level.finalY);
    }
  };
  std::vector<LevelInfo> levels;

  // Defines the bounding box covered by the Terrain
  CRSBounds bounds;

  // Add metadata of the specified Coordinate
  void add(const Grid &grid, const TileCoordinate *coordinate) {
    CRSBounds tileBounds = grid.tileBounds(*coordinate);
    i_zoom zoom = coordinate->zoom;

    if ((1 + zoom) > levels.size()) {
      levels.resize(1 + zoom, LevelInfo());
    }
    LevelInfo &level = levels[zoom];
    level.add(coordinate);

    if (bounds.getMaxX() == bounds.getMinX()) {
      bounds = tileBounds;
    }
    else {
      bounds.setMinX(std::min(bounds.getMinX(), tileBounds.getMinX()));
      bounds.setMinY(std::min(bounds.getMinY(), tileBounds.getMinY()));
      bounds.setMaxX(std::max(bounds.getMaxX(), tileBounds.getMaxX()));
      bounds.setMaxY(std::max(bounds.getMaxY(), tileBounds.getMaxY()));
    }
  }

  // Add metadata info
  void add(const TerrainMetadata &otherMetadata) {
    if (otherMetadata.levels.size() > 0) {
      const CRSBounds &otherBounds = otherMetadata.bounds;

      if(otherMetadata.levels.size() > levels.size())
      {
        levels.resize(otherMetadata.levels.size(), LevelInfo());
      }
      for (size_t i = 0; i < otherMetadata.levels.size(); i++) {
        levels[i].add(otherMetadata.levels[i]);
      }

      bounds.setMinX(std::min(bounds.getMinX(), otherBounds.getMinX()));
      bounds.setMinY(std::min(bounds.getMinY(), otherBounds.getMinY()));
      bounds.setMaxX(std::max(bounds.getMaxX(), otherBounds.getMaxX()));
      bounds.setMaxY(std::max(bounds.getMaxY(), otherBounds.getMaxY()));
    }
  }

  /// Output the layer.json metadata file
  /// http://help.agi.com/TerrainServer/RESTAPIGuide.html
  /// Example:
  /// https://assets.agi.com/stk-terrain/v1/tilesets/world/tiles/layer.json
  void writeJsonFile(const std::string &filename, const std::string &datasetName, const std::string &outputFormat = "Terrain", const std::string &profile = "geodetic", bool writeVertexNormals = false, bool hasWaterMask = false) const {
    FILE *fp = fopen(filename.c_str(), "w");

    if (fp == NULL) {
      throw CTBException("Failed to open metadata file");
    }

    fprintf(fp, "{\n");
    fprintf(fp, "  \"tilejson\": \"2.1.0\",\n");
    fprintf(fp, "  \"name\": \"%s\",\n", datasetName.c_str());
    fprintf(fp, "  \"description\": \"\",\n");
    fprintf(fp, "  \"version\": \"1.1.0\",\n");

    if (strcmp(outputFormat.c_str(), "Terrain") == 0) {
      fprintf(fp, "  \"format\": \"heightmap-1.0\",\n");
    }
    else if (strcmp(outputFormat.c_str(), "Mesh") == 0) {
      fprintf(fp, "  \"format\": \"quantized-mesh-1.0\",\n");
    }
    else {
      fprintf(fp, "  \"format\": \"GDAL\",\n");
    }
    fprintf(fp, "  \"attribution\": \"\",\n");
    fprintf(fp, "  \"schema\": \"tms\",\n");
    if (writeVertexNormals || hasWaterMask) {
      fprintf(fp, "  \"extensions\": [");
      if (writeVertexNormals) fprintf(fp, "\"octvertexnormals\"");
      if (writeVertexNormals && hasWaterMask) fprintf(fp, ", ");
      if (hasWaterMask) fprintf(fp, "\"watermask\"");
      fprintf(fp, " ],\n");
    }
    fprintf(fp, "  \"tiles\": [ \"{z}/{x}/{y}.terrain?v={version}\" ],\n");

    if (strcmp(profile.c_str(), "geodetic") == 0) {
      fprintf(fp, "  \"projection\": \"EPSG:4326\",\n");
    }
    else {
      fprintf(fp, "  \"projection\": \"EPSG:3857\",\n");
    }
    double minX = bounds.getMinX();
    double minY = bounds.getMinY();
    double maxX = bounds.getMaxX();
    double maxY = bounds.getMaxY();
    if (strcmp(profile.c_str(), "geodetic") == 0) {
      minX = std::max(minX, -180.0);
      minY = std::max(minY, -90.0);
      maxX = std::min(maxX, 180.0);
      maxY = std::min(maxY, 90.0);
    }
    fprintf(fp, "  \"bounds\": [ %.2f, %.2f, %.2f, %.2f ],\n",
      minX,
      minY,
      maxX,
      maxY);

    fprintf(fp, "  \"available\": [\n");
    for (size_t i = 0, icount = levels.size(); i < icount; i++) {
      const LevelInfo &level = levels[i];

      if (i > 0)
        fprintf(fp, "   ,[ ");
      else
        fprintf(fp, "    [ ");

      if (level.finalX >= level.startX) {
        fprintf(fp, "{ \"startX\": %li, \"startY\": %li, \"endX\": %li, \"endY\": %li }",
          level.startX,
          level.startY,
          level.finalX,
          level.finalY);
      }
      fprintf(fp, " ]\n");
    }
    fprintf(fp, "  ]\n");

    fprintf(fp, "}\n");
    fclose(fp);
  }
};

/// Create an empty root temporary elevation file (GTiff)
static std::string 
createEmptyRootElevationFile(std::string &fileName, const Grid &grid, const TileCoordinate& coord) {
  GDALDriver *poDriver = GetGDALDriverManager()->GetDriverByName("GTiff");

  if (poDriver == NULL) {
    throw CTBException("Could not retrieve GTiff GDAL driver");
  }

  // Create the geo transform for this temporary elevation tile.
  // We apply an 1-degree negative offset to avoid problems in borders.
  CRSBounds tileBounds = grid.tileBounds(coord);
  tileBounds.setMinX(tileBounds.getMinX() + 1);
  tileBounds.setMinY(tileBounds.getMinY() + 1);
  tileBounds.setMaxX(tileBounds.getMaxX() - 1);
  tileBounds.setMaxY(tileBounds.getMaxY() - 1);
  const i_tile tileSize = grid.tileSize() - 2;
  const double resolution = tileBounds.getWidth() / tileSize;
  double adfGeoTransform[6] = { tileBounds.getMinX(), resolution, 0, tileBounds.getMaxY(), 0, -resolution };

  // Create the spatial reference system for the file
  OGRSpatialReference oSRS;

  #if ( GDAL_VERSION_MAJOR >= 3 )
  oSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
  #endif
  
  if (oSRS.importFromEPSG(4326) != OGRERR_NONE) {
    throw CTBException("Could not create EPSG:4326 spatial reference");
  }
  char *pszDstWKT = NULL;
  if (oSRS.exportToWkt(&pszDstWKT) != OGRERR_NONE) {
    CPLFree(pszDstWKT);
    throw CTBException("Could not create EPSG:4326 WKT string");
  }

  // Create the GTiff file
  fileName += ".tif";
  GDALDataset *poDataset = poDriver->Create(fileName.c_str(), tileSize, tileSize, 1, GDT_Float32, NULL);

  // Set the projection
  if (poDataset->SetProjection(pszDstWKT) != CE_None) {
    poDataset->Release();
    CPLFree(pszDstWKT);
    throw CTBException("Could not set projection on temporary elevation file");
  }
  CPLFree(pszDstWKT);

  // Apply the geo transform
  if (poDataset->SetGeoTransform(adfGeoTransform) != CE_None) {
    poDataset->Release();
    throw CTBException("Could not set projection on temporary elevation file");
  }

  // Finally write the height data
  float *rasterHeights = (float *)CPLCalloc(tileSize * tileSize, sizeof(float));
  GDALRasterBand *heightsBand = poDataset->GetRasterBand(1);
  if (heightsBand->RasterIO(GF_Write, 0, 0, tileSize, tileSize, 
                            (void *)rasterHeights, tileSize, tileSize, GDT_Float32, 
                            0, 0) != CE_None) {
    CPLFree(rasterHeights);
    throw CTBException("Could not write heights on temporary elevation file");
  }
  CPLFree(rasterHeights);

  poDataset->FlushCache();
  poDataset->Release();
  return fileName;
}

/// Output GDAL tiles represented by a tiler to a directory
static void
buildGDAL(GDALSerializer &serializer, const RasterTiler &tiler, TerrainBuild *command, TerrainMetadata *metadata) {
  GDALDriver *poDriver = GetGDALDriverManager()->GetDriverByName(command->outputFormat);

  if (poDriver == NULL) {
    throw CTBException("Could not retrieve GDAL driver");
  }

  if (poDriver->pfnCreateCopy == NULL) {
    throw CTBException("The GDAL driver must be write enabled, specifically supporting 'CreateCopy'");
  }

  const char *extension = poDriver->GetMetadataItem(GDAL_DMD_EXTENSION);
  i_zoom startZoom = (command->startZoom < 0) ? tiler.maxZoomLevel() : command->startZoom,
    endZoom = (command->endZoom < 0) ? 0 : command->endZoom;

  RasterIterator iter(tiler, startZoom, endZoom);
  int currentIndex = 0;
  setIteratorSize(iter);

  while (!iter.exhausted()) {
    const TileCoordinate *coordinate = iter.GridIterator::operator*();
    if (metadata) metadata->add(tiler.grid(), coordinate);

    if (serializer.mustSerializeCoordinate(coordinate)) {
      GDALTile *tile = *iter;
      serializer.serializeTile(tile, poDriver, extension, command->creationOptions);
      delete tile;
    }

    ++iter;
    ++currentIndex;
    showProgress(currentIndex);
  }
}

/// Output terrain tiles represented by a tiler to a directory
static void
buildTerrain(TerrainSerializer &serializer, const TerrainTiler &tiler,
             TerrainBuild *command, TerrainMetadata *metadata,
             int threadIndex, int threadCount,
             const std::vector<TileCoordinate> *taskCoordinates) {
  i_zoom startZoom = (command->startZoom < 0) ? tiler.maxZoomLevel() : command->startZoom,
    endZoom = (command->endZoom < 0) ? 0 : command->endZoom;

  GDALDatasetReaderWithOverviews reader(tiler);
  const TilerOptions &options = tiler.getOptions();
  WaterMaskReader waterMaskReader(
    options.waterMaskDataset, options.waterMaskBand,
    options.waterMaskVector, options.waterMaskField,
    options.waterMaskBurnValue);

  if (taskCoordinates != NULL) {
    CTBCompactTileSerializer *compactSerializer =
      dynamic_cast<CTBCompactTileSerializer *>(&serializer);
    std::vector<const TerrainTile *> tileBatch;
    unsigned long long batchBundleKey = 0;
    bool hasBatchBundle = false;

    for (size_t i = 0; i < taskCoordinates->size(); ++i) {
      const TileCoordinate *coordinate = &taskCoordinates->at(i);
      if (metadata) metadata->add(tiler.grid(), coordinate);
      if (!serializer.mustSerializeCoordinate(coordinate)) {
        continue;
      }

      const unsigned long long currentBundleKey = bundleKey(*coordinate);
      if (hasBatchBundle && currentBundleKey != batchBundleKey &&
          !tileBatch.empty()) {
        compactSerializer->serializeTerrainTiles(tileBatch);
        for (size_t b = 0; b < tileBatch.size(); ++b)
          delete tileBatch[b];
        tileBatch.clear();
      }
      batchBundleKey = currentBundleKey;
      hasBatchBundle = true;

      TerrainTile *tile = tiler.createTile(tiler.dataset(), *coordinate, &reader);
      if (waterMaskReader.enabled()) {
        std::vector<unsigned char> mask =
          waterMaskReader.read(tiler.grid(), *coordinate);
        tile->setWaterMask(mask.data());
      }
      if (compactSerializer != NULL) {
        tileBatch.push_back(tile);
      } else {
        serializer.serializeTile(tile);
        delete tile;
      }
    }
    if (compactSerializer != NULL && !tileBatch.empty()) {
      compactSerializer->serializeTerrainTiles(tileBatch);
      for (size_t b = 0; b < tileBatch.size(); ++b)
        delete tileBatch[b];
    }
    return;
  }

  TerrainIterator iter(tiler, startZoom, endZoom);
  int currentIndex = 0;
  setIteratorSize(iter);
  while (!iter.exhausted()) {
    const TileCoordinate *coordinate = iter.GridIterator::operator*();
    if (metadata) metadata->add(tiler.grid(), coordinate);

    if (serializer.ownsCoordinate(coordinate, threadIndex, threadCount) &&
        serializer.mustSerializeCoordinate(coordinate)) {
      TerrainTile *tile = iter.operator*(&reader);
      if (waterMaskReader.enabled()) {
        std::vector<unsigned char> mask =
          waterMaskReader.read(tiler.grid(), *coordinate);
        tile->setWaterMask(mask.data());
      }
      serializer.serializeTile(tile);
      delete tile;
    }

    ++iter;
    ++currentIndex;
    showProgress(currentIndex);
  }
}

/// Output mesh tiles represented by a tiler to a directory
static void
buildMesh(MeshSerializer &serializer, const MeshTiler &tiler,
          TerrainBuild *command, TerrainMetadata *metadata,
          bool writeVertexNormals, int threadIndex, int threadCount,
          const std::vector<TileCoordinate> *taskCoordinates) {
  i_zoom startZoom = (command->startZoom < 0) ? tiler.maxZoomLevel() : command->startZoom,
    endZoom = (command->endZoom < 0) ? 0 : command->endZoom;

  // DEBUG Chunker:
  #if 0
  const string dirname = string(command->outputDir) + osDirSep;
  TileCoordinate coordinate(13, 8102, 6047);
  MeshTile *tile = tiler.createMesh(tiler.dataset(), coordinate);
  //
  const string txtname = CTBFileTileSerializer::getTileFilename(&coordinate, dirname, "wkt");
  const Mesh &mesh = tile->getMesh();
  mesh.writeWktFile(txtname.c_str());
  //
  CRSBounds bounds = tiler.grid().tileBounds(coordinate);
  double x = bounds.getMinX() + 0.5 * (bounds.getMaxX() - bounds.getMinX());
  double y = bounds.getMinY() + 0.5 * (bounds.getMaxY() - bounds.getMinY());
  CRSPoint point(x,y);
  TileCoordinate c = tiler.grid().crsToTile(point, coordinate.zoom);
  //
  const string filename = CTBFileTileSerializer::getTileFilename(&coordinate, dirname, "terrain");
  tile->writeFile(filename.c_str(), writeVertexNormals);
  delete tile;
  return;
  #endif

  GDALDatasetReaderWithOverviews reader(tiler);
  const TilerOptions &options = tiler.getOptions();
  WaterMaskReader waterMaskReader(
    options.waterMaskDataset, options.waterMaskBand,
    options.waterMaskVector, options.waterMaskField,
    options.waterMaskBurnValue);

  if (taskCoordinates != NULL) {
    CTBCompactTileSerializer *compactSerializer =
      dynamic_cast<CTBCompactTileSerializer *>(&serializer);
    std::vector<const MeshTile *> tileBatch;
    unsigned long long batchBundleKey = 0;
    bool hasBatchBundle = false;

    for (size_t i = 0; i < taskCoordinates->size(); ++i) {
      const TileCoordinate *coordinate = &taskCoordinates->at(i);
      if (metadata) metadata->add(tiler.grid(), coordinate);
      if (!serializer.mustSerializeCoordinate(coordinate)) {
        continue;
      }

      const unsigned long long currentBundleKey = bundleKey(*coordinate);
      if (hasBatchBundle && currentBundleKey != batchBundleKey &&
          !tileBatch.empty()) {
        compactSerializer->serializeMeshTiles(tileBatch, writeVertexNormals);
        for (size_t b = 0; b < tileBatch.size(); ++b)
          delete tileBatch[b];
        tileBatch.clear();
      }
      batchBundleKey = currentBundleKey;
      hasBatchBundle = true;

      MeshTile *tile = tiler.createMesh(tiler.dataset(), *coordinate, &reader);
      if (waterMaskReader.enabled()) {
        std::vector<unsigned char> mask =
          waterMaskReader.read(tiler.grid(), *coordinate);
        tile->setWaterMask(mask.data());
      }
      if (compactSerializer != NULL) {
        tileBatch.push_back(tile);
      } else {
        serializer.serializeTile(tile, writeVertexNormals);
        delete tile;
      }
    }
    if (compactSerializer != NULL && !tileBatch.empty()) {
      compactSerializer->serializeMeshTiles(tileBatch, writeVertexNormals);
      for (size_t b = 0; b < tileBatch.size(); ++b)
        delete tileBatch[b];
    }
    return;
  }

  MeshIterator iter(tiler, startZoom, endZoom);
  int currentIndex = 0;
  setIteratorSize(iter);
  while (!iter.exhausted()) {
    const TileCoordinate *coordinate = iter.GridIterator::operator*();
    if (metadata) metadata->add(tiler.grid(), coordinate);

    if (serializer.ownsCoordinate(coordinate, threadIndex, threadCount) &&
        serializer.mustSerializeCoordinate(coordinate)) {
      MeshTile *tile = iter.operator*(&reader);
      if (waterMaskReader.enabled()) {
        std::vector<unsigned char> mask =
          waterMaskReader.read(tiler.grid(), *coordinate);
        tile->setWaterMask(mask.data());
      }
      serializer.serializeTile(tile, writeVertexNormals);
      delete tile;
    }

    ++iter;
    ++currentIndex;
    showProgress(currentIndex);
  }
}

static void
buildMetadata(const RasterTiler &tiler, TerrainBuild *command, TerrainMetadata *metadata) {
  const string dirname = string(command->outputDir) + osDirSep;
  i_zoom startZoom = (command->startZoom < 0) ? tiler.maxZoomLevel() : command->startZoom,
    endZoom = (command->endZoom < 0) ? 0 : command->endZoom;

  const std::string filename = concat(dirname, "layer.json"); 

  RasterIterator iter(tiler, startZoom, endZoom);
  int currentIndex = incrementIterator(iter, 0);
  setIteratorSize(iter);

  while (!iter.exhausted()) {
    const TileCoordinate *coordinate = iter.GridIterator::operator*();
    if (metadata) metadata->add(tiler.grid(), coordinate);

    currentIndex = incrementIterator(iter, currentIndex);
    showProgress(currentIndex, filename);
  }
}

/**
 * Perform a tile building operation
 *
 * This function is designed to be run in a separate thread.
 */
static int
runTiler(const char *inputFilename, TerrainBuild *command, Grid *grid,
         TerrainMetadata *metadata, TileSerializers *serializers,
         int threadIndex, int threadCount,
         const std::vector<TileCoordinate> *taskCoordinates) {
  GDALDataset  *poDataset = (GDALDataset *) GDALOpen(inputFilename, GA_ReadOnly);
  if (poDataset == NULL) {
    cerr << "Error: could not open GDAL dataset" << endl;
    return 1;
  }

  // Metadata of only this thread, it will be joined to global later
  TerrainMetadata *threadMetadata = metadata ? new TerrainMetadata() : NULL;

  try {
    if (command->metadata) {
      const RasterTiler tiler(poDataset, *grid, command->tilerOptions);
      buildMetadata(tiler, command, threadMetadata);
    } else if (strcmp(command->outputFormat, "Terrain") == 0) {
      const TerrainTiler tiler(poDataset, *grid, command->tilerOptions);
      buildTerrain(*serializers->terrain, tiler, command, threadMetadata,
                   threadIndex, threadCount, taskCoordinates);
    } else if (strcmp(command->outputFormat, "Mesh") == 0) {
      const MeshTiler tiler(poDataset, *grid, command->tilerOptions, command->meshQualityFactor);
      buildMesh(*serializers->mesh, tiler, command, threadMetadata,
                command->vertexNormals, threadIndex, threadCount,
                taskCoordinates);
    } else {                    // it's a GDAL format
      const RasterTiler tiler(poDataset, *grid, command->tilerOptions);
      buildGDAL(*serializers->gdal, tiler, command, threadMetadata);
    }

  } catch (CTBException &e) {
    cerr << "Error: " << e.what() << endl;
    GDALClose(poDataset);
    delete threadMetadata;
    return 1;
  }

  GDALClose(poDataset);

  // Pass metadata to global instance.
  if (threadMetadata) {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);

    metadata->add(*threadMetadata);
    delete threadMetadata;
  }
  return 0;
}

int
main(int argc, char *argv[]) {
  // Specify the command line interface
  TerrainBuild command = TerrainBuild(argv[0], version.cstr);
  command.setUsage("[options] GDAL_DATASOURCE");
  command.option("-o", "--output-dir <dir>", "specify the output directory for the tiles (defaults to working directory)", TerrainBuild::setOutputDir);
  command.option("-f", "--output-format <format>", "specify the output format for the tiles. This is either `Terrain` (the default), `Mesh` (Chunked LOD mesh), or any format listed by `gdalinfo --formats`", TerrainBuild::setOutputFormat);
  command.option("-S", "--output-storage <storage>", "specify the output storage backend. This is either `directory` (the default) or `compact`", TerrainBuild::setOutputStorage);
  command.option("-p", "--profile <profile>", "specify the TMS profile for the tiles. This is either `geodetic` (the default) or `mercator`", TerrainBuild::setProfile);
  command.option("-W", "--water-mask-dataset <path>", "optional raster water-mask dataset path", TerrainBuild::setWaterMaskDataset);
  command.option("-B", "--water-mask-band <band>", "raster water-mask band index (default: 1, requires --water-mask-dataset)", TerrainBuild::setWaterMaskBand);
  command.option("-Y", "--water-mask-vector <path>", "optional vector water-mask dataset path (mutually exclusive with --water-mask-dataset)", TerrainBuild::setWaterMaskVector);
  command.option("-F", "--water-mask-field <field>", "optional vector field used to filter features when rasterizing (requires --water-mask-vector)", TerrainBuild::setWaterMaskField);
  command.option("-U", "--water-mask-burn-value <value>", "burn value used while rasterizing vector masks (0-255, default: 255, requires --water-mask-vector)", TerrainBuild::setWaterMaskBurnValue);
  command.option("-H", "--strict-height-validation", "reject non-finite and out-of-range elevation values instead of encoding them", TerrainBuild::setStrictHeightValidation);
  command.option("-c", "--thread-count <count>", "specify the number of threads to use for tile generation. On multicore machines this defaults to the number of CPUs", TerrainBuild::setThreadCount);
  command.option("-t", "--tile-size <size>", "specify the size of the tiles in pixels. This defaults to 65 for terrain tiles and 256 for other GDAL formats", TerrainBuild::setTileSize);
  command.option("-s", "--start-zoom <zoom>", "specify the zoom level to start at. This should be greater than the end zoom level", TerrainBuild::setStartZoom);
  command.option("-e", "--end-zoom <zoom>", "specify the zoom level to end at. This should be less than the start zoom level and >= 0", TerrainBuild::setEndZoom);
  command.option("-r", "--resampling-method <algorithm>", "specify the raster resampling algorithm.  One of: nearest; bilinear; cubic; cubicspline; lanczos; average; mode; max; min; med; q1; q3. Defaults to average.", TerrainBuild::setResampleAlg);
  command.option("-n", "--creation-option <option>", "specify a GDAL creation option for the output dataset in the form NAME=VALUE. Can be specified multiple times. Not valid for Terrain tiles.", TerrainBuild::addCreationOption);
  command.option("-z", "--error-threshold <threshold>", "specify the error threshold in pixel units for transformation approximation. Larger values should mean faster transforms. Defaults to 0.125", TerrainBuild::setErrorThreshold);
  command.option("-m", "--warp-memory <bytes>", "The memory limit in bytes used for warp operations. Higher settings should be faster. Defaults to a conservative GDAL internal setting.", TerrainBuild::setWarpMemory);
  command.option("-R", "--resume", "Do not overwrite existing files", TerrainBuild::setResume);
  command.option("-g", "--mesh-qfactor <factor>", "specify the factor to multiply the estimated geometric error to convert heightmaps to irregular meshes. Larger values should mean minor quality. Defaults to 1.0", TerrainBuild::setMeshQualityFactor);
  command.option("-l", "--layer", "only output the layer.json metadata file", TerrainBuild::setMetadata);
  command.option("-C", "--cesium-friendly", "Force the creation of missing root tiles to be CesiumJS-friendly", TerrainBuild::setCesiumFriendly);
  command.option("-N", "--vertex-normals", "Write 'Oct-Encoded Per-Vertex Normals' for Terrain Lighting, only for `Mesh` format", TerrainBuild::setVertexNormals);
  command.option("-q", "--quiet", "only output errors", TerrainBuild::setQuiet);
  command.option("-v", "--verbose", "be more noisy", TerrainBuild::setVerbose);

  // Parse and check the arguments
  command.parse(argc, argv);
  command.check();

  GDALAllRegister();

  if (command.strictHeightValidation &&
      strcmp(command.outputFormat, "Terrain") == 0) {
    GDALDataset *strictDataset = static_cast<GDALDataset *>(
      GDALOpen(command.getInputFilename(), GA_ReadOnly));
    if (!strictDataset) {
      cerr << "Error: strict height validation could not open source dataset" << endl;
      return 1;
    }
    GDALRasterBand *band = strictDataset->GetRasterBand(1);
    if (!band) {
      GDALClose(strictDataset);
      cerr << "Error: strict height validation requires at least one raster band" << endl;
      return 1;
    }

    double minMax[2] = {0.0, 0.0};
    if (band->ComputeRasterMinMax(FALSE, minMax) != CE_None) {
      GDALClose(strictDataset);
      cerr << "Error: strict height validation could not read source elevations" << endl;
      return 1;
    }
    double minimum = minMax[0];
    double maximum = minMax[1];
    int nodataSuccess = FALSE;
    double nodata = band->GetNoDataValue(&nodataSuccess);
    if (nodataSuccess) {
      if (nodata < -1000.0 || nodata > 12107.0) {
        GDALClose(strictDataset);
        cerr << "Error: strict height validation rejects NODATA elevation outside the Terrain range" << endl;
        return 1;
      }
    }
    if (!std::isfinite(minimum) || !std::isfinite(maximum)) {
      GDALClose(strictDataset);
      cerr << "Error: strict height validation failed: non-finite elevation" << endl;
      return 1;
    }
    if (minimum < -1000.0) {
      GDALClose(strictDataset);
      cerr << "Error: strict height validation failed: elevation below -1000 m" << endl;
      return 1;
    }
    if (maximum > 12107.0) {
      GDALClose(strictDataset);
      cerr << "Error: strict height validation failed: elevation above 12107 m" << endl;
      return 1;
    }
    GDALClose(strictDataset);
  }

  if (strcmp(command.outputStorage, "directory") != 0 &&
      strcmp(command.outputStorage, "compact") != 0) {
    cerr << "Error: Unknown output storage: " << command.outputStorage << endl;
    return 1;
  }
  if (strcmp(command.outputStorage, "compact") == 0 &&
      strcmp(command.outputFormat, "Terrain") != 0 &&
      strcmp(command.outputFormat, "Mesh") != 0) {
    cerr << "Error: Compact storage supports only Terrain and Mesh output formats" << endl;
    return 1;
  }
  if (validateWaterMaskOptions(command)) {
    return 1;
  }
  command.tilerOptions.waterMaskDataset = command.waterMaskDataset ?
    command.waterMaskDataset : "";
  command.tilerOptions.waterMaskBand = command.waterMaskBand;
  command.tilerOptions.waterMaskVector = command.waterMaskVector ?
    command.waterMaskVector : "";
  command.tilerOptions.waterMaskField = command.waterMaskField ?
    command.waterMaskField : "";
  command.tilerOptions.waterMaskBurnValue = command.waterMaskBurnValue;
  command.tilerOptions.strictHeightValidation = command.strictHeightValidation;

  // Set the output type
  if (command.verbosity > 1) {
    progressFunc = verboseProgress; // noisy
  } else if (command.verbosity < 1) {
    progressFunc = GDALDummyProgress; // quiet
  }

  // Check whether or not the output directory exists
  VSIStatBufL stat;
  if (VSIStatExL(command.outputDir, &stat, VSI_STAT_EXISTS_FLAG | VSI_STAT_NATURE_FLAG)) {
    cerr << "Error: The output directory does not exist: " << command.outputDir << endl;
    return 1;
  } else if (!VSI_ISDIR(stat.st_mode)) {
    cerr << "Error: The output filepath is not a directory: " << command.outputDir << endl;
    return 1;
  }

  // Define the grid we are going to use
  Grid grid;
  if (strcmp(command.profile, "geodetic") == 0) {
    int tileSize = (command.tileSize < 1) ? 65 : command.tileSize;
    grid = GlobalGeodetic(tileSize);
  } else if (strcmp(command.profile, "mercator") == 0) {
    int tileSize = (command.tileSize < 1) ? 256 : command.tileSize;
    grid = GlobalMercator(tileSize);
  } else {
    cerr << "Error: Unknown profile: " << command.profile << endl;
    return 1;
  }

  // Run the tilers in separate threads
  vector<future<int>> tasks;
  int threadCount = (command.threadCount > 0) ? command.threadCount : CPLGetNumCPUs();

  // Calculate metadata?
  const string dirname = string(command.outputDir) + osDirSep;
  const std::string filename = concat(dirname, "layer.json");
  const bool compactStorage = strcmp(command.outputStorage, "compact") == 0;
  TerrainMetadata *metadata =
    (command.metadata || compactStorage) ? new TerrainMetadata() : NULL;

  TileSerializers serializers;
  std::unique_ptr<CTBFileTileSerializer> fileSerializer;
  std::unique_ptr<CTBCompactTileSerializer> compactSerializer;
  if (compactStorage) {
    const bool useBundleLocks = threadCount <= 1;
    compactSerializer.reset(
      new CTBCompactTileSerializer(command.outputDir, command.resume,
                                   useBundleLocks));
    serializers.terrain = compactSerializer.get();
    serializers.mesh = compactSerializer.get();
  } else {
    fileSerializer.reset(
      new CTBFileTileSerializer(string(command.outputDir) + osDirSep,
                                command.resume));
    serializers.gdal = fileSerializer.get();
    serializers.terrain = fileSerializer.get();
    serializers.mesh = fileSerializer.get();
  }
  if (serializers.gdal) serializers.gdal->startSerialization();
  else serializers.terrain->startSerialization();

  std::vector<std::vector<TileCoordinate> > compactTasks =
    planCompactTileTasks(command.getInputFilename(), &command, &grid, threadCount);

  // Instantiate the threads using futures from a packaged_task
  for (int i = 0; i < threadCount ; ++i) {
    packaged_task<int(const char *, TerrainBuild *, Grid *, TerrainMetadata *,
                      TileSerializers *, int, int,
                      const std::vector<TileCoordinate> *)> task(runTiler); // wrap the function
    tasks.push_back(task.get_future()); // get a future
    const std::vector<TileCoordinate> *taskCoordinates =
      compactTasks.empty() ? NULL : &compactTasks[i];
    thread(move(task), command.getInputFilename(), &command, &grid, metadata,
           &serializers, i, threadCount, taskCoordinates).detach(); // launch on a thread
  }

  // Synchronise the completion of the threads
  for (auto &task : tasks) {
    task.wait();
  }

  // Get the value from the futures
  for (auto &task : tasks) {
    int retval = task.get();

    // return on the first encountered problem
    if (retval) {
      if (serializers.gdal) serializers.gdal->endSerialization();
      else serializers.terrain->endSerialization();
      delete metadata;
      return retval;
    }
  }
  // CesiumJS friendly?
  if (command.cesiumFriendly && (strcmp(command.profile, "geodetic") == 0) && command.endZoom <= 0) {

    // Create missing root tiles if it is necessary
    if (!command.metadata) {
      std::string dirName0 = string(command.outputDir) + osDirSep + "0" + osDirSep + "0";
      std::string dirName1 = string(command.outputDir) + osDirSep + "0" + osDirSep + "1";
      std::string tileName0 = dirName0 + osDirSep + "0.terrain";
      std::string tileName1 = dirName1 + osDirSep + "0.terrain";

      i_zoom missingZoom = 65535;
      ctb::TileCoordinate missingTileCoord(missingZoom, 0, 0);
      std::string missingTileName;

      bool tile0Exists = false;
      bool tile1Exists = false;
      if (compactStorage) {
        ctb::TileCoordinate coord0(0, 0, 0);
        ctb::TileCoordinate coord1(0, 1, 0);
        tile0Exists = compactSerializer->hasTile(&coord0);
        tile1Exists = compactSerializer->hasTile(&coord1);
      } else {
        tile0Exists = fileExists(tileName0);
        tile1Exists = fileExists(tileName1);
      }

      if (tile0Exists && !tile1Exists) {
        if (!compactStorage) VSIMkdir(dirName1.c_str(), 0755);
        missingTileCoord = ctb::TileCoordinate(0, 1, 0);
        missingTileName = tileName1;
      }
      else
      if (!tile0Exists && tile1Exists) {
        if (!compactStorage) VSIMkdir(dirName0.c_str(), 0755);
        missingTileCoord = ctb::TileCoordinate(0, 0, 0);
        missingTileName = tileName0;
      }
      if (missingTileCoord.zoom != missingZoom) {
        globalIteratorIndex = 0; // reset global iterator index
        command.startZoom = 0;
        command.endZoom = 0;
        if (compactStorage) {
          missingTileName = string(command.outputDir) + osDirSep +
            "ctb-empty-root-" + to_string(missingTileCoord.x);
        }
        missingTileName = createEmptyRootElevationFile(missingTileName, grid, missingTileCoord);
        const int rootResult =
          runTiler(missingTileName.c_str(), &command, &grid, NULL, &serializers,
                   0, 1, NULL);
        VSIUnlink(missingTileName.c_str());
        if (rootResult) {
          if (serializers.gdal) serializers.gdal->endSerialization();
          else serializers.terrain->endSerialization();
          delete metadata;
          return rootResult;
        }
      }
    }

    // Fix available indexes.
    if (metadata && metadata->levels.size() > 0) {
      TerrainMetadata::LevelInfo &level = metadata->levels.at(0);
      level.startX = 0;
      level.startY = 0;
      level.finalX = 1;
      level.finalY = 0;
    }
  }

  if (serializers.gdal) serializers.gdal->endSerialization();
  else serializers.terrain->endSerialization();

  // Write Json metadata file?
  if (metadata) {
    std::string datasetName(command.getInputFilename());
    datasetName = datasetName.substr(datasetName.find_last_of("/\\") + 1);
    const size_t rfindpos = datasetName.rfind('.');
    if (std::string::npos != rfindpos) datasetName = datasetName.erase(rfindpos);

    metadata->writeJsonFile(filename, datasetName, std::string(command.outputFormat),
                            std::string(command.profile), command.vertexNormals,
                            command.waterMaskDataset != NULL ||
                            command.waterMaskVector != NULL);
    delete metadata;
  }

  return 0;
}
