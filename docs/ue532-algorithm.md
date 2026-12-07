# UE 5.3.2 Nanite 构建算法对照

本项目是独立的几何构建器，以本地 **UE 5.3.2 的普通静态网格路径**为算法参考，输出供配套 Vulkan 渲染器读取的 `.nanitemesh` v1，不生成 UE 原生资源。下表中的 UE 源码路径相对于 `Engine/Source/Developer/NaniteBuilder/Private`。

| 环节 / UE 源码入口 | UE 5.3.2 | 本项目 |
| --- | --- | --- |
| 输入与构建设置（`NaniteBuilder.cpp`） | 接收 Static Mesh 管线处理后的几何、顶点属性、材质分段和 Nanite 设置。支持按设置裁剪 Nanite 数据，并在需要时生成 fallback 网格。 | [`Mesh`](../include/nanite/build.hpp#L12) 只接收位置和三角形索引；OBJ 路径保留输入坐标和绕序。Mip 0 保留完整三角形，不生成材质数据或 fallback 网格。 |
| 三角形分簇（`ClusterTriangles`、`GraphPartitioner.cpp` 的 `PartitionStrict` / `BisectGraph`） | 用反向几何边和空间连边建加权图，再用 METIS 递归二分。空间连边参考连通分量，三角形路径还传入材质索引。 | [`cluster_mesh()`](../src/partition.cpp#L137) 也用反向几何边和 METIS；空间补边取 Morton 顺序中还没有边的相邻项。`124` 是分区目标参数之一，不是最小簇大小；硬上限是 128 个三角形、256 个顶点。几何邻接按位置查找，打包时按原始顶点索引重映射。 |
| Cluster 分组（`ClusterDAG.cpp` 的 `BuildDAG`） | 按共享外部边和空间邻近性分组；不超过 32 个 cluster 时直接归为一组。来自同一次归约的兄弟 cluster 和其他 cluster 使用不同的共享边权。 | [`groups_for()`](../src/dag.cpp#L52) 也以 32 为组大小上限，但用本项目的反向边和 Morton 补边规则，不区分兄弟 cluster。即使输入几何相同，两边的簇和组也不一定相同。 |
| 网格简化与重分簇（`Cluster.cpp` 的 `FCluster::Simplify`、`ClusterDAG.cpp` 的 `DAGReduce`） | 用带属性权重和边约束的 QEM，锁定跨组边界位置。先估算目标父簇数，再按父簇容量给简化预算；重分簇超出数量预算时，从未简化的合并网格重新尝试。另有根组处理。 | [`build_dag()`](../src/dag.cpp#L117) 合并后按位置焊接，用纯位置 QEM 尝试将三角形减到约一半。保护跨组共享边、点接触和有向边的出现次数。不重试更紧的预算；不能生成可接受粗版本的组成为终止组，仍参与后续边界保护。 |
| LOD 误差（`FCluster::Simplify`、`DAGReduce`） | 将本轮 quadric 最大合并误差开平方并换回原模型尺度，再与输入 cluster 的最大误差取 `max`。 | [`simplify()`](../src/simplify.cpp#L162) 用 QEM 选择折叠，另外跟踪顶点沿折叠路径的累计位移。LOD 阈值取「子级最大误差 + 本轮最大轨迹位移」，向上舍入到 FP16。两边都让同次归约的粗 cluster 共享 LOD 球和阈值，不是逐个粗 cluster 独立测误差。 |
| BVH 树形（`NaniteEncode.cpp` 的 `BuildHierarchies` / `BuildHierarchyTopDown`） | 每个页内 `GroupPart` 是一个叶项。先按 mip 分桶，桶内先分配四叉子树容量，再比较三轴划分的 AABB 表面积。按 mip 顺序拼接顶层，不再做空间排序。 | [`layout()`](../src/layout.cpp#L184) 已采用相同的主要步骤，并在顶层提升未填满的 mip 根节点的子项。**对齐的是建树策略，不是逐节点输出**：上游分组和分页仍不同，BVH 也不是把 LOD DAG 的替换边改成树枝。 |
| BVH 内部剔除（`BuildHierarchyRecursive`） | 对子项 AABB 取并集，另用父 LOD 球包住各子 LOD 球；取最小 `MinLODError` 和最大 `MaxParentLODError`。 | [`internal()`](../src/layout.cpp#L24) 也合并几何 AABB，但仅在子项 LOD 球的中心和半径相同、且阈值均有限时，才写入同一个球及最大阈值；否则写 `+∞`，跳过该内部槽位的 LOD 剔除。视锥和 HZB 剔除仍然有效。 |
| 分页和编码（`NaniteEncode.cpp` 的 `Encode` / `AssignClustersToPages` / `WritePages`） | 处理材质范围和 cluster 约束，量化位置及属性；按从粗到细的 mip 再按 Morton 顺序编排组，写入压缩页、常驻根页、流送页、依赖和引用修补数据。 | 按组顺序和 64 KiB 预算填页，直接写 `float3` 位置与局部 `u32` 索引；配套渲染器整段上传 ClusterPageData。只改建树不会重排页内数据。容器字段见[文件格式](format.md)。 |

## 进一步对齐时要验证什么

- **分簇、归约或误差规则**：这些改动可能改变 cluster 成员、粗网格或切换距离。用同一输入先比较各级 cluster 数、三角形数和边界，再在近景、过渡区和远景比较实际 LOD cut、轮廓与接缝。若尝试对齐父簇预算和重试，每次应从同一份未简化的合并网格开始，避免继承上一轮折叠的状态。
- **放宽内部节点的「共用 LOD 球」条件**：当前共用球意味着父子使用相同的投影量，取最大阈值就能保证父槽位被跳过时所有子项也能跳过。同一 mip 并不意味着同一个球；改成「包住各子球 + 取最大阈值」后，投影量也变了，**空间包含不等于当前 Vulkan 投影函数下的剔除安全**。要保留 `+∞` 的传播，并验证父槽位剔除时没有任何本应保留的叶槽位被跳过，否则可能出现缺面。可固定资产和相机、关闭视锥与 HZB，对比默认路径与 `--no-bvh-lod-prune` 的最终 cluster 集合；重点覆盖相机在球内、球跨近裁剪面、非均匀缩放和 LOD 切换临界处。
- **原生编码和流送**：改变分页顺序与移植 UE 压缩格式是两件事。前者可以保留 v1 格式，用解码后的几何与 cluster 集合做回归；后者需要构建器与运行时一起支持量化、解码、页依赖和流送，不能只改输出字节。

## 本地配置与构建

```powershell
cmake --preset msvc-x64
cmake --build --preset debug
cmake --build --preset release
```

构建需要 CMake 3.24 或更高版本以及 Visual Studio 2022 的 C++ 工具链，可独立于 UE 和 Vulkan SDK 运行。默认启用 METIS；若输入只需要单个 cluster，可在配置时传入 `-DNANITE_ENABLE_METIS=OFF`。

METIS 源码归档的 SHA-256 固定在 `cmake/Metis.cmake`。离线构建时，可传入 `-DFETCHCONTENT_SOURCE_DIR_METIS_SOURCE=<匹配版本的源码解压目录>`。启用 METIS 时，如果源码缺失或目录无效，CMake 会在配置阶段报错。
