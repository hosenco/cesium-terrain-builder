file(REMOVE_RECURSE "${TEST_WORK}")
file(MAKE_DIRECTORY "${TEST_WORK}/output")
file(WRITE "${TEST_WORK}/pixel.raw" "A")
file(WRITE "${TEST_WORK}/input.vrt" [=[
<VRTDataset rasterXSize="1" rasterYSize="1">
  <SRS>EPSG:4326</SRS>
  <GeoTransform>-100, 1, 0, -9, 0, -1</GeoTransform>
  <VRTRasterBand dataType="Byte" band="1" subClass="VRTRawRasterBand">
    <SourceFilename relativeToVRT="1">pixel.raw</SourceFilename>
    <ImageOffset>0</ImageOffset>
    <PixelOffset>1</PixelOffset>
    <LineOffset>1</LineOffset>
    <ByteOrder>LSB</ByteOrder>
  </VRTRasterBand>
</VRTDataset>
]=])
file(WRITE "${TEST_WORK}/water.geojson" [=[
{
  "type": "FeatureCollection",
  "features": [
    {
      "type": "Feature",
      "properties": { "class": "water" },
      "geometry": {
        "type": "Polygon",
        "coordinates": [[
          [-99.5, -9.5],
          [-99.0, -9.5],
          [-99.0, -9.0],
          [-99.5, -9.0],
          [-99.5, -9.5]
        ]]
      }
    }
  ]
}
]=])

set(ENV{PATH} "${CTB_LIBRARY_DIR};${GDAL_BIN_DIR};$ENV{PATH}")
set(ENV{GDAL_DATA} "${GDAL_DATA_DIR}")
set(ENV{PROJ_LIB} "${PROJ_DATA_DIR}")

execute_process(
  COMMAND "${CTB_TILE}" --help
  RESULT_VARIABLE help_result
  OUTPUT_VARIABLE help_stdout
  ERROR_VARIABLE help_stderr
)
if(NOT help_result EQUAL 0)
  message(FATAL_ERROR "ctb-tile --help failed\n${help_stdout}\n${help_stderr}")
endif()
foreach(opt
  "--water-mask-dataset"
  "--water-mask-band"
  "--water-mask-vector"
  "--water-mask-field"
  "--water-mask-burn-value")
  string(FIND "${help_stdout}" "${opt}" opt_pos)
  if(opt_pos EQUAL -1)
    message(FATAL_ERROR "Help output missing ${opt}")
  endif()
endforeach()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-dir "${TEST_WORK}/output"
    --water-mask-band 2
    "${TEST_WORK}/input.vrt"
  RESULT_VARIABLE band_result
  OUTPUT_VARIABLE band_stdout
  ERROR_VARIABLE band_stderr
)
if(band_result EQUAL 0)
  message(FATAL_ERROR "--water-mask-band without --water-mask-dataset must fail")
endif()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-dir "${TEST_WORK}/output"
    --water-mask-field class
    "${TEST_WORK}/input.vrt"
  RESULT_VARIABLE field_result
  OUTPUT_VARIABLE field_stdout
  ERROR_VARIABLE field_stderr
)
if(field_result EQUAL 0)
  message(FATAL_ERROR "--water-mask-field without --water-mask-vector must fail")
endif()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-dir "${TEST_WORK}/output"
    --water-mask-dataset "${TEST_WORK}/input.vrt"
    --water-mask-vector "${TEST_WORK}/water.geojson"
    "${TEST_WORK}/input.vrt"
  RESULT_VARIABLE exclusive_result
  OUTPUT_VARIABLE exclusive_stdout
  ERROR_VARIABLE exclusive_stderr
)
if(exclusive_result EQUAL 0)
  message(FATAL_ERROR "Raster and vector water-mask inputs must be mutually exclusive")
endif()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-dir "${TEST_WORK}/output"
    --water-mask-dataset "${TEST_WORK}/input.vrt"
    --water-mask-band 2
    "${TEST_WORK}/input.vrt"
  RESULT_VARIABLE dataset_band_result
  OUTPUT_VARIABLE dataset_band_stdout
  ERROR_VARIABLE dataset_band_stderr
)
if(dataset_band_result EQUAL 0)
  message(FATAL_ERROR "Invalid --water-mask-band must fail when mask dataset is provided")
endif()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-dir "${TEST_WORK}/output"
    --water-mask-vector "${TEST_WORK}/water.geojson"
    --water-mask-field missing
    "${TEST_WORK}/input.vrt"
  RESULT_VARIABLE vector_field_result
  OUTPUT_VARIABLE vector_field_stdout
  ERROR_VARIABLE vector_field_stderr
)
if(vector_field_result EQUAL 0)
  message(FATAL_ERROR "Unknown --water-mask-field must fail")
endif()

execute_process(
  COMMAND "${GDAL_BIN_DIR}/gdal_translate.exe"
    -ot Int16 -scale 65 65 -1500 -1500
    "${TEST_WORK}/input.vrt" "${TEST_WORK}/negative.tif"
  RESULT_VARIABLE negative_create_result
  OUTPUT_VARIABLE negative_create_stdout
  ERROR_VARIABLE negative_create_stderr
)
if(NOT negative_create_result EQUAL 0)
  message(FATAL_ERROR "Could not create negative-elevation fixture\n${negative_create_stdout}\n${negative_create_stderr}")
endif()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-dir "${TEST_WORK}/output"
    --strict-height-validation
    "${TEST_WORK}/negative.tif"
  RESULT_VARIABLE strict_negative_result
  OUTPUT_VARIABLE strict_negative_stdout
  ERROR_VARIABLE strict_negative_stderr
)
if(strict_negative_result EQUAL 0)
  message(FATAL_ERROR "--strict-height-validation must reject elevations below -1000 m")
endif()
string(FIND "${strict_negative_stderr}" "below -1000 m" strict_negative_message)
if(strict_negative_message EQUAL -1)
  message(FATAL_ERROR "Strict negative-height error lacks the lower-bound diagnostic")
endif()

execute_process(
  COMMAND "${CTB_TILE}"
    --thread-count 1 --start-zoom 0 --end-zoom 0
    --output-format Mesh --output-dir "${TEST_WORK}/output"
    --strict-height-validation
    "${TEST_WORK}/negative.tif"
  RESULT_VARIABLE mesh_negative_result
  OUTPUT_VARIABLE mesh_negative_stdout
  ERROR_VARIABLE mesh_negative_stderr
)
if(NOT mesh_negative_result EQUAL 0)
  message(FATAL_ERROR "Mesh strict validation should allow valid negative seabed elevations")
endif()
