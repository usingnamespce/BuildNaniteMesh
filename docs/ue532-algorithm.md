# UE 5.3.2 Nanite 构建算法对照

本文对照 UE 5.3.2 静态网格的 Nanite 构建管线（源码位于 `Engine/Source/Developer/NaniteBuilder/Private`），梳理 `BuildNaniteMesh` 在各阶段的实现方式与核心差异。

## 逐阶段对照

| 环节与 UE 源码入口 | UE 5.3.2 | BuildNaniteMesh |
| --- | --- | --- |
| **输入与配置**<br>`NaniteBuilder.cpp` | 接收 Static Mesh 管线处理后的几何、法线/UV/顶点色、材质分段与 Nanite 设置；支持裁剪与生成 fallback 网格。 | [`Mesh`](../include/nanite/build.hpp#L12) 仅接收位置与三角形索引，保留原始坐标与绕序；Mip 0 保留完整三角形，不处理材质与 fallback 网格。 |
| **三角形分簇**<br>`ClusterTriangles`<br>`GraphPartitioner.cpp` (`PartitionStrict` / `BisectGraph`) | 按反向几何边与空间连边构建加权图，METIS 递归二分；空间连边参考连通分量并考虑材质索引。 | [`cluster_mesh()`](../src/partition.cpp#L137) 同样按反向几何边建图并用 METIS 二分，空间补边沿 Morton 序连接无邻接的相邻面。目标大小 124 个三角形，硬上限 128 三角形、256 顶点；邻接按位置匹配，打包时重映射为局部索引。 |
| **Cluster 分组**<br>`ClusterDAG.cpp` (`BuildDAG`) | 按共享外部边与空间邻近性分组（上限 32 个 cluster，不足则直接成组）；对来自同一次归约的兄弟 cluster 赋予独立边权。 | [`groups_for()`](../src/dag.cpp#L52) 同样以 32 为分组上限，使用反向边与 Morton 补边权重，不区分兄弟 cluster。 |
| **网格简化与重分簇**<br>`Cluster.cpp` (`FCluster::Simplify`)<br>`ClusterDAG.cpp` (`DAGReduce`) | 使用属性加权与边约束的 QEM，锁定跨组边界；先估算目标父簇数并按容量给简化预算，若重分簇超预算则从未简化的合并网格收紧预算重试，并单独处理根组。 | [`build_dag()`](../src/dag.cpp#L117) 组内按位置焊接，纯位置 QEM 单轮尝试缩减约 50% 三角形，保护跨组边界、点接触与有向边多重性；不做多轮预算重试，无法有效缩减的组保留为终止组并继续锁定邻接边界。 |
| **LOD 误差**<br>`FCluster::Simplify` / `DAGReduce` | 取本轮 quadric 最大合并误差的平方根（换回模型尺度），再与子级最大误差取 `max`。同次归约的粗 cluster 共享 LOD 球与阈值。 | [`simplify()`](../src/simplify.cpp#L162) 用 QEM 选择折叠边，同时累计顶点轨迹位移；阈值取「子级最大误差 + 本轮最大轨迹位移」并向上舍入为 FP16。同次归约的粗 cluster 同样共享 LOD 球与阈值。 |
| **BVH 建树策略**<br>`NaniteEncode.cpp` (`BuildHierarchies` / `BuildHierarchyTopDown`) | 每个页内 `GroupPart` 作为叶节点；先按 mip 分桶，桶内预分配完全四叉子树容量并比较三轴 AABB 表面积做空间二分，最后按 mip 顺序合并顶层。 | [`layout()`](../src/layout.cpp#L184) 采用相同建树策略：按 mip 分桶独立建四叉树（完全四叉容量分配 + 三轴 AABB 表面积最优二分），顶层按 mip 顺序拼接并提升未填满的 mip 根节点子项。 |
| **BVH 内部剔除**<br>`BuildHierarchyRecursive` | 合并子项 AABB，并用父 LOD 球包围所有子 LOD 球；聚合最小 `MinLODError` 与最大 `MaxParentLODError`。 | [`internal()`](../src/layout.cpp#L24) 合并子项 AABB；仅当所有子项共享完全相同的 LOD 球且阈值有限时，写入该球及最大阈值；否则写 `+∞` 跳过该内部节点的 LOD 剔除（视锥与 HZB 剔除仍生效）。 |
| **分页与编码**<br>`NaniteEncode.cpp` (`Encode` / `AssignClustersToPages` / `WritePages`) | 量化位置与属性，按从粗到细 mip + Morton 序排列组；输出压缩页、常驻根页、流送页、页依赖与 fixup 数据。 | 按组顺序和 64 KiB 预算填页，直接写入 `float3` 位置与局部 `u32` 索引到单文件 `.nanitemesh` (v1)，渲染端整段上传常驻。详见[文件格式说明](format.md)。 |

## 后续进一步对齐的关注点

如果后续希望继续向 UE 原生实现靠拢，主要集中在以下三个方向：

1. **简化预算与多轮重试**
   对齐 `DAGReduce` 的父簇预算控制时，若重分簇数量超限，需要从同一份未简化的合并网格重新以更紧的三角形预算执行简化，避免沿用上一轮的折叠状态。误差模型也可替换为纯 QEM 平方根误差，以缩小与 UE 原生切换距离的差异。
2. **放宽 BVH 内部节点的 LOD 剔除条件**
   当前仅在子树共享同一 LOD 球时做内部 LOD 剔除，原因是父子节点使用完全相同的屏幕空间投影量，取最大阈值天然安全。若改为 UE 式的「父球包围子球 + 取最大误差」，需结合渲染端的球投影函数验证单调性（重点测试相机在球内、球跨近裁剪面、非均匀缩放与临界切换处），可通过对比默认导出与 `--no-bvh-lod-prune` 的最终 cluster 集合确保不漏面。
3. **页面重排与压缩流送**
   调整组和页的排列顺序（从粗到细 mip + Morton 序）可在现有 `.nanitemesh` v1 容器内直接完成；而位置/属性量化压缩、常驻根页与按需流送则属于格式演进，需要构建器与渲染端同步实现解码和页依赖机制。

## 构建配置说明

```powershell
cmake --preset msvc-x64
cmake --build --preset debug
cmake --build --preset release
```

- 环境要求：CMake 3.24+、Visual Studio 2022 C++ 工具链（独立于 UE 和 Vulkan SDK）。
- 默认启用 METIS 5.1.0（源码归档 SHA-256 校验固定在 [`cmake/Metis.cmake`](../cmake/Metis.cmake)）。
- 离线构建可指定本地解压目录：`-DFETCHCONTENT_SOURCE_DIR_METIS_SOURCE=<path>`。
- 若仅测试单 cluster 输入，可通过 `-DNANITE_ENABLE_METIS=OFF` 关闭 METIS 依赖。
