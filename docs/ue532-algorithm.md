# UE 5.3.2 Nanite 构建算法对照

本项目以本地 UE 5.3.2 源码为算法参考，独立构建。下表中的 UE 源码路径均相对于 `Engine/Source/Developer/NaniteBuilder/Private`。

| UE 源码位置 | UE 5.3.2 的普通静态网格路径 | 本项目的实现 |
| --- | --- | --- |
| `NaniteBuilder.cpp`：`ClusterTriangles` | 按端点位置匹配方向相反的边，为加权三角形图补充空间连边，再以 `124` 和 `128` 为目标参数调用 `PartitionStrict`。`124` 用于指导分区大小，`128` 是硬上限。 | 几何邻接由顶点位置决定，顶点身份仍由网格索引区分。保留三角形绕序，并限制每个 cluster 最多 128 个三角形、256 个顶点。 |
| `GraphPartitioner.cpp`：`PartitionStrict` / `BisectGraph` | 反复调用加权的 `METIS_PartGraphRecursive`，每次将图划分为两部分，直至分区大小满足上限。这条构建路径走递归二分。 | 固定 METIS 版本和建图顺序，使用本项目的分图策略生成 cluster 成员。 |
| `ClusterDAG.cpp`：`BuildDAG` / `DAGReduce` | 按共享外部边和空间邻近性为 cluster 分组，分区目标参数为 `8` 和 `32`。当前级最多有 32 个 cluster 时，整级作为一组归约。组内合并后，将三角形数量向约一半的目标简化，再重新分簇。同一次归约生成的所有父级 cluster 共用 LOD 球与误差，并使父级误差至少等于输入 cluster 的最大误差。 | 构建多对多的有向无环图（DAG），显式记录每次归约的输入和输出。DAG 描述替换关系，BVH 负责遍历与剔除。 |
| `Cluster.cpp`：`FCluster::Simplify` | 使用顶点属性加权的二次误差度量（QEM），锁定跨组共享边的顶点位置，并在归约后保留外部边信息。 | 使用仅基于位置的 QEM，另用模型空间的位移估计驱动渲染时的 LOD 选择，并检验不同 LOD 之间的接缝。 |
| `NaniteEncode.cpp`：`Encode` / `BuildHierarchies` | 约束 cluster、量化数据、分配页、构建四叉 BVH，再写入 UE 原生数据。原始工程用于对照的本地 UE 5.3.2 自定义导出逻辑在层次结构构建完成之后、调用 `WritePages` 之前写出文件。 | 按教程配套渲染器的格式写入顶点位置、索引和 BVH，页容量与引用编码遵循渲染器的读取约定。 |

## 本地配置与构建

```powershell
cmake --preset msvc-x64
cmake --build --preset debug
cmake --build --preset release
```

构建需要 CMake 3.24 或更高版本以及 Visual Studio 2022 的 C++ 工具链，可独立于 UE 和 Vulkan SDK 运行。默认启用 METIS；若输入只需要单个 cluster，可在配置时传入 `-DNANITE_ENABLE_METIS=OFF`。

METIS 源码归档的 SHA-256 固定在 `cmake/Metis.cmake`。离线构建时，可传入 `-DFETCHCONTENT_SOURCE_DIR_METIS_SOURCE=<匹配版本的源码解压目录>`。启用 METIS 时，如果源码缺失或目录无效，CMake 会在配置阶段报错。
