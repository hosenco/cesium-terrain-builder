# 3D Tiles 水面与海底支持分析报告

## Executive Summary

本工程当前主产物是 Cesium Terrain（`heightmap-1.0` / `quantized-mesh-1.0` + `layer.json`），不是 OGC 3D Tiles `tileset.json` 体系；因此水面高程和海底地形的处理能力主要由本工程与 quantized-mesh 语义共同决定。

最新 OGC 3D Tiles 1.1（22-025r4）对高度的核心语义是相对参考椭球（WGS84 ellipsoid），不是海平面专用语义。规范未定义专门的“水面/海底”内建类型；这部分应通过内容建模与 metadata 自定义。

本仓库已具备 Terrain water mask 的读写承载能力（tile payload 层），但生成流程仍默认“全陆地，无水掩码”。海底方面：Mesh 路径可承载负高程，但 Heightmap 路径使用 `(height + 1000) * 5 -> uint16_t`，低于 -1000 米的数据存在溢出或回绕风险。

当前没有预留传递独立 water-mask 文件或数据源的参数。`ctb-tile` 只有一个 DEM 数据源，`TilerOptions` 没有 mask 配置，`GDALDatasetReader` 默认只读取高程数据集的第一个波段。因此需要新增独立参数、配置和双数据源读取逻辑。

Compact 格式兼容最小改造版：无需修改 bundle/index 协议，只需接通 mask 数据源、完整 mask 写入和负高程保护。

## 一、概念与规范边界

### 1.1 Water mask 与 seabed

- **Water mask** 表示该位置表面是否为水，用于决定是否应用水面渲染效果。
- **Seabed** 表示该位置的实际海底地形高程，是一套独立的地形高度数据。
- 海域区域可以同时满足两个含义：surface mask 为 water，高程字段为负值的海底地形。

### 1.2 规范语义

1. `boundingVolume.region` 的高度是相对 WGS84 ellipsoid 的椭球高，可正可负，不是海平面专用字段。
2. 3D Tiles 1.1 核心规范未发现专门的 seabed/bathymetry 内建语义；water 在规范中主要出现在 bounding/culling 等示例语境，不是强制数据模型。
3. 3D Tiles Metadata 可附着于 tileset、tile 和 content，并支持自定义类、属性和语义。可将 `waterLevel`、`depthBelowDatum`、`bathymetrySource`、不确定度等建模为自定义属性，同时复用 `TILESET_CRS_*` 和高度包围范围等内建语义。

## 二、本工程当前状态

### 2.1 Water mask

- `Terrain` 支持 1 字节全陆/全水值和 256×256 mixed mask 存储，并在序列化时写入 `.terrain` payload。
- 当前构造器默认 `setIsLand()`；`ctb-tile` 注释明确没有设置 water mask，所有瓦片均按陆地处理。
- 当前没有完整 mixed-mask public setter，只有 `setIsWater()` 和 `setIsLand()`。
- Mesh 路径只实现了 oct-encoded normals 扩展（ID 1），尚未写入 water-mask 扩展（ID 2）。

结论：**格式可承载，生成逻辑未接通**。

### 2.2 Seabed / 负高程

- Mesh 路径已写入 float `minimumHeight/maximumHeight`，vertex height 可通过 min/max 范围量化并恢复负值。
- Heightmap 路径仍使用固定公式编码到 `uint16_t`。低于 -1000 米或超过当前上限的数据无法安全表示。

结论：**Mesh 相对可承载负高程，Heightmap 深海数据不安全**。

### 2.3 数据源关系

- Seabed 高程通常来自 DEM 或 bathymetry raster。
- Water mask 应由独立的水体数据指定。海洋、湖泊、河流和海岸线都可以作为水体范围；不能仅靠 DEM 负高程可靠推导所有内陆水体。
- 建议支持两类输入：
  - GDAL 可读栅格：`--water-mask-dataset` 和可选 `--water-mask-band`
  - 矢量水体/海岸线：`--water-mask-vector`，必要时可指定字段和 burn value

## 三、Compact 格式兼容性

### 3.1 是否兼容

Compact 格式兼容最小改造版：

- Compact V2 只负责写入 gzip 后的 tile payload 和维护 bundle/index，不解析 tile 内部语义。
- Terrain 和 Mesh payload 都可以继续使用现有 compact writer，无需修改 40-bit offset / 24-bit size 索引协议。

因此，新增 water mask 或更严格的 seabed 高程保护不要求改变 compact bundle 格式。

### 3.2 当前不兼容或风险点

1. `ctb-info` 读取单个 `.terrain` 文件，不直接读取 compact bundle。
2. 混合 mask 可能使单 tile payload 增大，但 24-bit size 字段仍需遵循现有边界。
3. `layer.json` 缺少明确的新扩展协商字段，Mesh 新增 water-mask 时需要声明能力。
4. 非 resume 的覆盖写入会保留旧数据槽并使 bundle 增长。
5. 当前无外部 water-mask 输入接口。

### 3.3 升级建议

#### 最小改造版

1. 新增 raster/矢量 mask 数据源及 CLI 参数。
2. 在 `TilerOptions` 保存 mask 配置。
3. 在共享数据读取层按 tile 读取和对齐 mask。
4. 为 `Terrain` 增加完整 256×256 mixed-mask setter。
5. 为 Mesh 增加 extension ID 2。
6. Terrain 严格模式在写入前校验高度范围；越界失败，不静默 clamp。
7. Compact 协议不变，保留兼容轨道。

#### 完整增强版

1. 保留现有 compact/directory 格式作为兼容轨。
2. 增加可选增强轨，用于扩展声明和自定义 metadata。
3. 需要独立水面几何时，再新增 3D Tiles 独立 content。

回滚策略：无 mask 数据源时保持旧的全陆/旧编码行为；只有显式启用新功能才改变输出。

## 四、分阶段实施计划

### Phase 1：CLI 与 mask 数据源

- 增加 raster 和 vector 输入。
- 扩展 `TilerOptions` 和 `TerrainBuild`。
- 校验互斥参数、数据源可读性和 CRS。
- 不传入 mask 时保持全陆的既有行为。

### Phase 2：共享 mask 读取

- 按瓦片读取 mask。
- 支持 raster/矢量 CRS 对齐。
- 为 worker 线程提供线程安全的数据集生命周期。
- 统一输出 `0=land,255=water`，允许中间值表达海岸过渡。

### Phase 3：Terrain 与负高程

- 增加 mixed-mask setter 和 roundtrip 测试。
- 检查有限值、NODATA、-1000 米下界和 12107 米上界。
- 越界时直接失败并报告 tile coordinate 和 source elevation。

### Phase 4：Mesh

- 从共享 mask 读取器传入 Mesh。
- 输出 1-byte 全陆/全水 mask 或 65536-byte mixed mask。
- 写入 quantized-mesh extension header ID 2。
- 保留 normals extension ID 1。
- strict 模式校验 mesh bounds 和量化结果。

### Phase 5：存储与测试

- Directory Terrain/Mesh 测试。
- Compact Terrain/Mesh 测试。
- Legacy 默认输出回归测试。
- Compact resume/replacement 测试。
- Raster/vector CRS、mixed/all-land/all-water、NODATA、negative-height 测试。

## 五、关键改造文件

- `tools/ctb-tile.cpp`：CLI、配置传递、layer.json 能力声明。
- `src/GDALTiler.hpp`：扩展 `TilerOptions`。
- `src/GDALDatasetReader.hpp/.cpp`：共享 raster mask 读取与资源生命周期。
- `src/TerrainTiler.hpp/.cpp`：Terrain mask 采样和严格高程校验。
- `src/MeshTiler.hpp/.cpp`：Mesh mask 采样和状态传递。
- `src/TerrainTile.hpp/.cpp`：mixed-mask API 和序列化。
- `src/MeshTile.hpp/.cpp`：water-mask extension ID 2。
- `src/CTBFileTileSerializer.cpp`：目录存储传递。
- `src/CTBCompactTileSerializer.cpp`：compact payload 写入，无协议修改。
- `tests/*`：新增 fixture 与回归测试。

## 置信度评估

- **高确定性**：当前未接通 water-mask 生成、默认全陆、compact 可承载 payload-level 变化、规范未内建 seabed/water 业务语义。
- **中确定性**：真实 DEM 的负高程范围、旧客户端对新 Mesh 扩展的兼容矩阵、实际数据的水体边界质量。
- **假设**：优先保持 compact 与现有客户端兼容，采用渐进式启用与严格失败策略。

## 最新规范核验

- 最新已发布 OGC 版本为 3D Tiles 1.1（22-025r4，2023-01-12）。
- 2.0 内容目前属于草案，包含 CRS/高度语义方向，但尚不构成已发布规范。

## Evidence

- [tools/ctb-tile.cpp:25-26](D:\Projects\hosenco\cesium-terrain-builder\tools\ctb-tile.cpp#L25-L26)
- [tools/ctb-tile.cpp:453-515](D:\Projects\hosenco\cesium-terrain-builder\tools\ctb-tile.cpp#L453-L515)
- [tools/ctb-tile.cpp:766-795](D:\Projects\hosenco\cesium-terrain-builder\tools\ctb-tile.cpp#L766-L795)
- [src/GDALTiler.hpp:40-46](D:\Projects\hosenco\cesium-terrain-builder\src\GDALTiler.hpp#L40-L46)
- [src/GDALDatasetReader.cpp:37-47](D:\Projects\hosenco\cesium-terrain-builder\src\GDALDatasetReader.cpp#L37-L47)
- [src/TerrainTiler.cpp:32-39](D:\Projects\hosenco\cesium-terrain-builder\src\TerrainTiler.cpp#L32-L39)
- [src/TerrainTile.cpp:78-87](D:\Projects\hosenco\cesium-terrain-builder\src\TerrainTile.cpp#L78-L87)
- [src/TerrainTile.cpp:254-277](D:\Projects\hosenco\cesium-terrain-builder\src\TerrainTile.cpp#L254-L277)
- [src/TerrainTile.hpp:119-127](D:\Projects\hosenco\cesium-terrain-builder\src\TerrainTile.hpp#L119-L127)
- [src/MeshTile.cpp:331-369](D:\Projects\hosenco\cesium-terrain-builder\src\MeshTile.cpp#L331-L369)
- [src/CTBCompactTileSerializer.cpp:77-88](D:\Projects\hosenco\cesium-terrain-builder\src\CTBCompactTileSerializer.cpp#L77-L88)
- [src/EsriCompactCacheV2Writer.cpp:152-217](D:\Projects\hosenco\cesium-terrain-builder\src\EsriCompactCacheV2Writer.cpp#L152-L217)
- [OGC 3D Tiles 1.1](https://docs.ogc.org/cs/22-025r4/22-025r4.html)
- [3D Tiles metadata](https://github.com/CesiumGS/3d-tiles/blob/b4eedf8fa441beb7360d25d30903a6672cff5f1e/specification/README.adoc)
