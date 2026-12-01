# Cesium 地形（Terrain/Elevation）数据格式调研报告

> 调研基准：CesiumJS main 分支（截至 1.135，2025-11-03；官网当前发布版本 1.147，2026-11-02）。
> 本工程基线：cesium-terrain-builder (ctb)，`ctb-tile` 的 `Terrain` 与 `Mesh` 两种输出。
> 各论断均附一手来源：官方源码、spec、CHANGES.md、教程。

## Executive Summary

1. **CesiumJS 原生可消费的地形格式共 4 种编码**：
   - **heightmap-1.0**（Cesium 自有 heightmap 规范，`.terrain` gzipped uint16 高程网格）
   - **quantized-mesh-1.0**（Cesium 自有量化网格规范，`.terrain` gzipped 二进制网格）
   - **LERC**（Esri 有限误差栅格压缩，经 ArcGIS ImageServer 提供）
   - **3D Tiles（隐式瓦片 + glTF mesh）**（2025-11 起，实验性，`Cesium3DTilesTerrainProvider`）
2. **主流格式是 quantized-mesh-1.0**。Cesium ion（含 Cesium World Terrain）默认产出和消费 quantized-mesh；官方教程明确称 quantized-mesh "optimized for terrain streaming"；官方 wiki 上 heightmap-1.0 的历史副本注明"此格式已废弃（deprecated），不应再使用，建议改用 quantized-mesh"。但 CesiumJS 源码中 heightmap-1.0 仍被 `CesiumTerrainProvider` 完整支持。
3. **ctb 的 `Mesh` 输出就是 quantized-mesh-1.0**，并非独立的 "chunked-lod" 线格式。"Chunked LOD" 只是 CLI 帮助文本中对网格生成方式（逐 chunk 的 LOD 简化）的描述；写出的 `.terrain` 文件严格遵循 quantized-mesh-1.0 二进制布局，`layer.json` 声明 `"format": "quantized-mesh-1.0"`，因此 CesiumJS 的 `CesiumTerrainProvider` 可以原生消费。
4. ctb 的 `Terrain` 输出是 heightmap-1.0（`(height + 1000) * 5 -> uint16`，0.2 m 精度，-1000 m 偏移），同样是 CesiumJS 原生支持的格式。
5. 2023–2025 年 CesiumJS 侧地形相关的唯一格式级新增是 1.135 的实验性 `Cesium3DTilesTerrainProvider`（把 3D Tiles 当地形加载）；其余变化均为工程性重构（`fromUrl` 异步化，1.104 引入 / 1.107 移除旧构造方式）。Google Photorealistic 3D Tiles 属于 3D Tiles mesh 瓦片集（`Cesium3DTileset` 消费），不是地形 Provider 格式。

---

## 一、本工程（ctb）现有输出格式基线

`ctb-tile` 的 `-f/--output-format` 支持三种取值：`Terrain`（默认）、`Mesh`、以及任意 GDAL 导出格式（`tools/ctb-tile.cpp:1103`）。前两者的 Cesium 相关编码如下（`layer.json` 写入逻辑见 `tools/ctb-tile.cpp:655-661`）：

| 输出格式 | layer.json format 字段 | 实际编码 |
|---|---|---|
| `Terrain` | `heightmap-1.0` | 65×65 uint16 高程网格 + 子瓦片标志字节 + water mask，gzip 压缩 |
| `Mesh` | `quantized-mesh-1.0` | quantized-mesh-1.0 二进制网格 + 可选 octvertexnormals 扩展 + water mask，gzip 压缩 |

**Terrain（heightmap-1.0）编码细节**（`src/TerrainTiler.cpp:35-50`、`src/TerrainTile.cpp`）：

- 高程存储为 `(height + 1000) * 5` 后的 uint16 小端值，即 1/5 米（0.2 m）为最小单位、以 -1000 m 为零点偏移——与官方 heightmap-1.0 规范完全一致（"Each height is the number of 1/5 meter units above -1000 meters"）。
- 网格 65×65，相邻瓦片边缘重叠；heights 之后是 1 字节子瓦片存在位掩码（SW=1, SE=2, NW=4, NE=8），再是 water mask（全陆/全水时 1 字节，混合时按规范为 256×256 字节）。
- `src/TerrainTiler.cpp:43-44` 有严格校验：高程低于 -1000 m 时抛异常（防止 uint16 回绕），说明 heightmap 路径的 -1000 m 下限是硬约束。

**Mesh（quantized-mesh-1.0）编码细节**（`src/MeshTile.hpp:39-40`、`src/MeshTile.cpp:247` 起的写入实现）：

- 写出 quantized-mesh 规范的 `QuantizedMeshHeader`（ECEF 中心坐标 double×3、min/max height float×2、包围球 double×4、horizon occlusion point double×3），随后是 zigzag 增量编码的量化顶点（u/v/height 各 uint16）、索引、以及 oct 编码的顶点法线扩展（扩展 ID 1，`octEncode` 实现）。
- `MeshTiler` 使用源自 CesiumJS `TerrainProvider.js` 的 `heightmapTerrainQuality = 0.25` 估算几何误差（`src/MeshTiler.cpp:129-136`）。
- `tools/ctb-tile.cpp:1103` 的 CLI 帮助把 `Mesh` 描述为 "Chunked LOD mesh"，但这是对生成算法的描述，**线上格式就是 quantized-mesh-1.0**（chunked-lod 是 Geoverse/mesh 简化算法名，不是 Cesium 消费的线协议）。

**结论（核实 doc/3d-tiles-water-seabed-support.md 的说法）**：该文档说"主产物是 heightmap-1.0 / quantized-mesh-1.0 + layer.json"是准确的——`Terrain` 对应 heightmap-1.0，`Mesh` 对应 quantized-mesh-1.0，两者都通过 `layer.json`（TileJSON 2.1.0 派生）声明，瓦片 URL 模板 `{z}/{x}/{y}.terrain?v={version}`，可选声明 `octvertexnormals` / `watermask` 扩展（`tools/ctb-tile.cpp:646-686`）。两种输出不能混用，写哪套由 `-f` 参数决定。

---

## 二、CesiumJS 支持的地形格式与 Provider 全清单

CesiumJS 当前（main 分支 `packages/engine/Source/Core/`）存在的地形 Provider 共 7 个（来源：[GitHub 目录列表](https://github.com/CesiumGS/cesium/tree/main/packages/engine/Source/Core)，2025-11 核对）：`CesiumTerrainProvider`、`ArcGISTiledElevationTerrainProvider`、`GoogleEarthEnterpriseTerrainProvider`、`VRTheWorldTerrainProvider`、`EllipsoidTerrainProvider`、`CustomHeightmapTerrainProvider`、`Cesium3DTilesTerrainProvider`（实验性）。

### 2.1 CesiumTerrainProvider —— heightmap-1.0 与 quantized-mesh-1.0

- **格式**：该 Provider 同时支持两种 Cesium 自有格式。`layer.json` 的 `format` 字段决定解析路径；源码校验逻辑为 `format === "heightmap-1.0"` 或 `format.indexOf("quantized-mesh-1.") === 0`，其余直接报错 "The tile format ... is invalid or not supported"（`CesiumTerrainProvider.js:150-167`，[源码](https://github.com/CesiumGS/cesium/blob/main/packages/engine/Source/Core/CesiumTerrainProvider.js)）。官方 API 文档同样只列出这两种格式（[CesiumTerrainProvider 文档](https://cesium.com/learn/cesiumjs/ref-doc/CesiumTerrainProvider.html)）。
- **layer.json 语义**：TileJSON 2.1.0 派生的清单文件，声明 `format`、`tileurl` 模板、`projection`（EPSG:4326 默认 / EPSG:3857）、`scheme`（tms 默认 / slippyMap）、`bounds`、`available`（金字塔层级可用性）及 `extensions`；规范仓库为 [CesiumGS/quantized-mesh](https://github.com/CesiumGS/quantized-mesh) 的 [`SPECIFICATION.md`](https://github.com/CesiumGS/quantized-mesh/blob/master/SPECIFICATION.md)。
- **heightmap-1.0**：TMS 布局 + global-geodetic profile 的四叉树 heightmap 金字塔，65×65 顶点重叠边缘，gzip 传输，uint16 小端 1/5 m 单位、-1000 m 偏移；其后为子瓦片位掩码与 water mask（[官方规范 wiki: heightmap-1.0](https://github.com/CesiumGS/cesium/wiki/heightmap-1.0)）。注意该 wiki 的历史副本开头注明："This format is deprecated and should not be used. Consider quantized-mesh instead."（[heightmap-1.0-terrain-format.md](https://github.com/CesiumGS/cesium/wiki/heightmap-1.0-terrain-format)）——这是文档层面的弃用提示，`CesiumTerrainProvider` 源码仍完整支持该格式。
- **quantized-mesh-1.0**：TMS 四叉树网格金字塔，gzip 二进制：`QuantizedMeshHeader` → zigzag 增量编码的量化顶点 → 索引 → Edge indices → 可选扩展。扩展机制：每个扩展以 `unsigned char extensionId + unsigned int extensionLength` 头开始，已定义 ID：1 = Oct-Encoded Per-Vertex Normals（octvertexnormals）、2 = Water Mask（watermask）、3 = Metadata；客户端按 `Accept: application/vnd.quantized-mesh;extensions=octvertexnormals-watermask` 请求（[quantized-mesh 规范](https://github.com/CesiumGS/quantized-mesh)）。CesiumJS 端对应 `QuantizedMeshExtensionIds`（`CesiumTerrainProvider.js:540` 附近，`OCT_VERTEX_NORMALS: 1`、`WATER_MASK: 2` 等）。

### 2.2 ArcGISTiledElevationTerrainProvider —— LERC 编码

- 2019-07-01 CesiumJS 1.59 新增（PR [#7940](https://github.com/CesiumGS/cesium/pull/7940)："Adds `ArcGISTiledElevationTerrainProvider` to support LERC encoded terrain from ArcGIS ImageServer"，[CHANGES.md](https://github.com/CesiumGS/cesium/blob/main/CHANGES.md)）。
- 消费 ArcGIS ImageServer / Elevation services 返回的 **LERC**（Limited Error Raster Compression，Esri 编码）瓦片，服务以 `layer.json` 之外的 ArcGIS REST JSON（`tileInfo` 等）自描述（[官方文档](https://cesium.com/learn/cesiumjs/ref-doc/ArcGISTiledElevationTerrainProvider.html)）。

### 2.3 GoogleEarthEnterpriseTerrainProvider

- 2017-05-01 CesiumJS 1.33 新增（PR [#5189](https://github.com/CesiumGS/cesium/pull/5189)，CHANGES.md），读取 Google Earth Enterprise 服务器发布的地形包（`GEServer` 的 quadtree packet 格式，`snoop`/`dbRoot` 元数据 + 自有二进制高程包）（[官方文档](https://cesium.com/learn/cesiumjs/ref-doc/GoogleEarthEnterpriseTerrainProvider.html)；GEE 服务器本体已由 Google 开源于 [google/earthenterprise](https://github.com/google/earthenterprise)）。
- 属于小众/遗留场景（私有 GEE 部署），非主流方向。

### 2.4 VRTheWorldTerrainProvider

- 最早一批地形 Provider（2013-02-15 官方 Terrain Tutorial 即列出 `CesiumTerrainProvider`、`ArcGisImageServerTerrainProvider`、`VRTheWorldTerrainProvider`，CHANGES.md 早期条目），消费 VT MAK VR-TheWorld Server 的 XML heightmap 服务（[官方文档](https://cesium.com/learn/cesiumjs/ref-doc/VRTheWorldTerrainProvider.html)；[VT MAK 产品页](https://www.mak.com/mak-one/tools/vr-theworld-server)）。
- 1.104 起构造方式迁移为 `fromUrl`（1.107 移除旧构造器，CHANGES.md），格式本身仍在支持，但属于小众遗留接口。

### 2.5 EllipsoidTerrainProvider —— 平坦基准

- 不请求任何数据，程序化生成 WGS84 椭球面（零地形）。`viewer` 不设 `terrainProvider`/`terrain` 时的默认状态（[官方文档](https://cesium.com/learn/cesiumjs/ref-doc/EllipsoidTerrainProvider.html)；[官方教程 Visualizing 3D Terrain](https://cesium.com/learn/cesiumjs-learn/cesiumjs-terrain/)）。

### 2.6 CustomHeightmapTerrainProvider —— 回调式高程

- 2021-07-01 CesiumJS 1.83 新增（PR [#9604](https://github.com/CesiumGS/cesium/pull/9604)，CHANGES.md）："a simple TerrainProvider that gets height values from a callback function"。
- 本身不是线格式，而是把"任意来源的高程"（包括客户端解码的自定义编码，如社区 terrarium/RGB PNG）接入 CesiumJS 的官方通道（[官方文档](https://cesium.com/learn/cesiumjs/ref-doc/CustomHeightmapTerrainProvider.html)）。

### 2.7 Cesium3DTilesTerrainProvider —— 3D Tiles 作为地形（2025 新增，实验性）

- 2025-11-03 CesiumJS 1.135 新增（CHANGES.md："Added experimental support for loading 3D Tiles as terrain, via `Cesium3DTilesTerrainProvider`"，PR [#12963](https://github.com/CesiumGS/cesium/pull/12963)，issue [#12296](https://github.com/CesiumGS/cesium/issues/12296)）。
- 源码显示其消费 **3D Tiles 隐式瓦片集（ImplicitTileset）**，内容为 glTF/GLB mesh，并叠加 metadata schema（`Cesium3DTilesTerrainProvider.js`，`@experimental` 标注；[源码](https://github.com/CesiumGS/cesium/blob/main/packages/engine/Source/Core/Cesium3DTilesTerrainProvider.js)）。官方明确 "This feature is not final and is subject to change without Cesium's standard deprecation policy."
- 这是 2023–2025 期间 CesiumJS 唯一新增的**格式级**地形能力；官方博客/文档中 Google Photorealistic 3D Tiles、voxel（`Cesium3DTilesVoxelProvider`）均属 3D Tiles 体系而非地形 Provider 格式，其中 Photorealistic 3D Tiles 是照片级 mesh 瓦片集，由 `Cesium3DTileset` 消费，不参与地形高程采样（[官方教程 Visualizing 3D Terrain](https://cesium.com/learn/cesiumjs-learn/cesiumjs-terrain/)）。

### 2.8 已移除的历史 Provider

- **ArcGisImageServerTerrainProvider**：1.31 宣布因浏览器缺乏 TIFF 支持将移除（[#4981](https://github.com/CesiumGS/cesium/pull/4981)），1.32（2017）正式删除（CHANGES.md）。它后来被 `ArcGISTiledElevationTerrainProvider`（LERC）取代。

### 2.9 社区格式（非 Cesium 官方，注意归属）

- **Terrarium / Terrain-RGB**：MapTiler 的 Terrain-RGB 与 AWS Terrain Tiles（Open Data，`s3://elevation-tiles-prod/terrarium`）使用的 PNG RGB 高度编码，属于**社区/厂商格式，CesiumJS 原生不消费**。在 Cesium 生态中的使用路径是客户端自行解码后经 `CustomHeightmapTerrainProvider` 或自写 `TerrainProvider` 注入。ctb 若要对接这类数据源，应在 GDAL 读取层解决，与输出格式无关。

---

## 三、主流格式分析

| 格式 | Provider | 官方地位 | 证据 |
|---|---|---|---|
| quantized-mesh-1.0 | CesiumTerrainProvider | **当前主流与推荐方向** | Cesium ion / Cesium World Terrain 默认格式；官方教程称其 "optimized for terrain streaming"；官方 heightmap wiki 副本建议改用 quantized-mesh |
| heightmap-1.0 | CesiumTerrainProvider | 仍受支持，文档层面已提示 deprecated | wiki 历史副本："This format is deprecated and should not be used"；源码仍完整支持 |
| LERC | ArcGISTiledElevationTerrainProvider | Esri 生态专用 | 1.59 新增，绑定 ArcGIS ImageServer |
| 3D Tiles + glTF | Cesium3DTilesTerrainProvider | 实验性新方向 | 1.135 (2025-11) 新增，无稳定承诺 |
| GEE packet | GoogleEarthEnterpriseTerrainProvider | 遗留 | 仅 GEE 私有部署场景 |
| VR-TheWorld XML | VRTheWorldTerrainProvider | 遗留 | 2013 年至今小众服务 |
| （无数据） | EllipsoidTerrainProvider | 默认平坦地球 | — |

**哪个是主流、为什么是 quantized-mesh-1.0**：

1. **Cesium ion 默认即 quantized-mesh**。官方教程的地形 Provider 列表中，`CesiumTerrainProvider` 的描述是 "supports quantized-mesh terrain tiles, optimized for terrain streaming. Compatible with terrain served by Cesium ion or output from the 3D tiling pipeline"（[Visualizing 3D Terrain](https://cesium.com/learn/cesiumjs-learn/cesiumjs-terrain/)）；Cesium World Terrain、Cesium World Elevation 等 ion 官方地形资产都经 `CesiumTerrainProvider`/`createWorldTerrainAsync` 以 quantized-mesh 流式提供（同页；`createWorldTerrainAsync.js` 位于引擎源码 Core 目录）。
2. **官方文档弃用提示**：heightmap-1.0 的 wiki 历史副本明确写 "This format is deprecated and should not be used. Consider quantized-mesh instead."（[heightmap-1.0-terrain-format.md](https://github.com/CesiumGS/cesium/wiki/heightmap-1.0-terrain-format)）。
3. **技术原因**：quantized-mesh 把高度场转成不规则的简化三角网（TIN），在同等视觉精度下数据量显著小于固定 65×65 采样率的 heightmap，且可携带法线/watermask/metadata 扩展，兼顾地形流式传输与视锥/地平线剔除（horizon occlusion point）（[quantized-mesh 规范](https://github.com/CesiumGS/quantized-mesh)）。
4. **工具生态**：官方与社区主流切片工具（本 ctb 的 Mesh 路径、Cesium ion 的 terrain tiling pipeline、martini 类简化器等）都以 quantized-mesh 为目标格式。

需要注意：heightmap-1.0 并未在 CesiumJS **代码**中弃用，大量既有自托管服务（含本 ctb 的默认 `Terrain` 输出）仍以 heightmap-1.0 发布并能被 CesiumJS 直接消费；"deprecated" 目前是文档层面的方向指引，不构成兼容性风险。

---

## 四、对本工程（ctb）的启示

1. **两种输出均为主流可消费格式**：`Terrain`（heightmap-1.0）与 `Mesh`（quantized-mesh-1.0）都在 CesiumJS `CesiumTerrainProvider` 支持范围内，无需新增格式即可被 Cesium 消费。若要与 Cesium ion 对齐，`Mesh`（quantized-mesh-1.0）是推荐路径。
2. **"Chunked LOD" 不是 Cesium 线格式**：CLI 帮助文本（`tools/ctb-tile.cpp:1103`）容易让人误以为存在第三种 "chunked-lod" Cesium 格式；实际写出的就是 quantized-mesh-1.0。建议仅在文档中把它解释为生成算法。
3. **heightmap 的 -1000 m 下限**：`(height + 1000) * 5 -> uint16` 决定了 heightmap 路径无法表达低于 -1000 m 的海底地形（`src/TerrainTiler.cpp:43-44` 已做严格校验）；海底/深湖场景应走 `Mesh` 路径（详见 doc/3d-tiles-water-seabed-support.md）。
4. **扩展能力已对齐官方规范**：ctb 写入的 `octvertexnormals`（ID 1）与 watermask（ID 2）正是 quantized-mesh 规范与 `CesiumTerrainProvider` 的 `requestVertexNormals`/`requestWaterMask` 所要求的扩展；`layer.json` 的 `extensions` 声明与官方协商机制一致。
5. **中期关注 3D Tiles 地形方向**：`Cesium3DTilesTerrainProvider`（1.135，实验性）代表 Cesium 官方把地形并入 3D Tiles/glTF 生态的意图。其落地尚无稳定性承诺，ctb 现阶段不必改造；若未来 ion 的地形上传管线转向 3D Tiles，可再评估把 ctb 输出接到 3D Tiles 切片链路（`ctb` 已有的 3D Tiles/Compact 基础设施可复用）。
6. **社区格式兼容**：terrarium/Terrain-RGB 等社区高程编码不是 Cesium 官方格式，只能经 `CustomHeightmapTerrainProvider` 等客户端解码通道消费；ctb 的输出不需要也不应该向这类格式靠拢。

---

## 参考来源

| # | 来源 | 类型 | 日期/版本 |
|---|---|---|---|
| 1 | [CesiumTerrainProvider.js 源码](https://github.com/CesiumGS/cesium/blob/main/packages/engine/Source/Core/CesiumTerrainProvider.js)（format 校验 150-167 行；QuantizedMeshExtensionIds） | 官方源码 | main，2025-11 核对 |
| 2 | [heightmap-1.0 规范（Cesium 官方 wiki）](https://github.com/CesiumGS/cesium/wiki/heightmap-1.0) | 官方 spec | 现行 |
| 3 | [heightmap-1.0-terrain-format.md（历史副本，含 deprecated 声明）](https://github.com/CesiumGS/cesium/wiki/heightmap-1.0-terrain-format) | 官方 spec | 现行 |
| 4 | [CesiumGS/quantized-mesh 规范仓库（含 SPECIFICATION.md，layer.json/扩展定义）](https://github.com/CesiumGS/quantized-mesh) | 官方 spec | 现行 |
| 5 | [CesiumJS CHANGES.md](https://github.com/CesiumGS/cesium/blob/main/CHANGES.md)（1.33 #5189、1.32 移除 ArcGisImageServerTerrainProvider、1.59 #7940、1.83 #9604、1.104/1.107 fromUrl 迁移、1.135 #12963/#12296） | 官方 changelog | main，2025-11 核对 |
| 6 | [Cesium3DTilesTerrainProvider.js 源码（@experimental）](https://github.com/CesiumGS/cesium/blob/main/packages/engine/Source/Core/Cesium3DTilesTerrainProvider.js) | 官方源码 | 1.135+ |
| 7 | [官方教程 Visualizing 3D Terrain（Provider 清单、Cesium World Terrain、Google Photorealistic 3D Tiles 定位）](https://cesium.com/learn/cesiumjs-learn/cesiumjs-terrain/) | 官方文档 | 2025 核对 |
| 8 | [CesiumJS 参考文档各 Provider 页](https://cesium.com/learn/cesiumjs/ref-doc/CesiumTerrainProvider.html)（ArcGISTiledElevationTerrainProvider / GoogleEarthEnterpriseTerrainProvider / VRTheWorldTerrainProvider / EllipsoidTerrainProvider / CustomHeightmapTerrainProvider） | 官方文档 | 2025 核对 |
| 9 | 本仓库源码：`src/TerrainTiler.cpp`、`src/TerrainTile.cpp`、`src/TerrainTile.hpp`、`src/MeshTile.cpp`、`src/MeshTile.hpp`、`src/MeshTiler.cpp`、`tools/ctb-tile.cpp` | 代码基线 | 当前工作区 |
