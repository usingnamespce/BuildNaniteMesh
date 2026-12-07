# BuildNaniteMesh

BuildNaniteMesh 是一个独立的 C++20 Nanite 网格构建器。它将三角化的静态 OBJ 编译成单个自描述的 `.nanitemesh` 容器文件（内含 80 字节文件头、层次剔除 BVH 段与分页后的 Cluster 几何段），供配套的 Vulkan 渲染器 [NaniteWithVulkan](https://github.com/usingnamespce/NaniteWithVulkan) 直接读取。工程用 CMake 构建，以 UE 5.3.2 的静态网格 Nanite 构建路径为算法参考，输入和输出由本项目独立处理。

版本对照分为两条线：**UE 5.3.2 源码用于对照构建算法**；原始工程 `ref/` 中的 **UE 5.5 教程导出样例用于对照 Vulkan 渲染器的文件布局**。UE 5.3.2 的函数入口见 [算法对照笔记](docs/ue532-algorithm.md)，两种输出文件的字段见 [文件格式](docs/format.md)。

## 算法流程

```text
三角化 OBJ → 三角形邻接图 → Mip 0 clusters
                              ↓
                     分组 → 简化 → 重分簇（逐级重复）
                              ↓
                     LOD DAG → 分页 + 四叉 BVH → 单文件 .nanitemesh
```

1. **读取网格**（[`app/obj.cpp`](app/obj.cpp)、[`src/build.cpp`](src/build.cpp)）。校验三角面和索引，保留对象空间坐标与三角形绕序。构建阶段使用位置和三角形索引，Mip 0 保存输入的完整几何。
2. **构建 Mip 0**（[`src/partition.cpp`](src/partition.cpp)）。按端点位置匹配方向相反的边，建立加权三角形邻接图；再按 Morton 顺序补充低权重的空间连接。几何位置用于查找邻接；打包时把原始顶点索引重映射为各 cluster 的局部索引。用 METIS 递归二分，每个 cluster 最多包含 **128 个三角形、256 个顶点**。
3. **逐级生成粗网格**（[`src/dag.cpp`](src/dag.cpp)、[`src/simplify.cpp`](src/simplify.cpp)）。当前级的 cluster 按共享边和空间邻近性分组。组内按位置焊接，锁住跨组边界和接触点，再用纯位置 QEM（Quadric Error Metrics，二次误差度量）进行边折叠，以约一半三角形为目标。归约后的网格重新分簇，生成下一 mip；无法有效归约的组保留为终止组，并继续参与邻组的边界保护。
4. **记录替换关系和 LOD 误差**（[`src/dag.cpp`](src/dag.cpp)）。一次归约可以用多个粗 cluster 替换一组细 cluster，因此形成多对多的 LOD DAG。每次替换共用一个序列化 LOD 球和一个切换阈值。阈值取子级最大误差加上本次归约的顶点轨迹位移估计，再向上舍入为 FP16。锁定的边界使相邻组可以独立选择粗细级别。
5. **分页、构建 BVH 并打包单文件**（[`src/layout.cpp`](src/layout.cpp)、[`src/format.cpp`](src/format.cpp)）。按 64 KiB 的预算打包页面，将组拆成页内连续的 cluster 范围，再按 mip 分桶，每桶独立构建四叉空间 BVH（先分配子树容量，再比较三轴划分的 AABB 表面积），最后将各 mip 的入口接到同一棵顶层树。BVH 内部只有在后代使用同一个序列化 LOD 球且阈值均为有限值时，才聚合有限阈值用于提前剔除。最终合并写入单个自描述的 `.nanitemesh` (v1) 文件：80 字节文件头（魔数、版本、绕序、包围盒、树深与段偏移）+ BVH 段 + ClusterPageData 段。

**DAG 决定哪些 cluster 成组替换，BVH 决定如何快速找到并剔除它们。** Vulkan 渲染器从单一 `.nanitemesh` 文件中读取 BVH 与 ClusterPageData 两段数据，通过 LOD 球和阈值选择一组覆盖网格的 cluster（LOD cut），同一画面可以同时使用多个 mip。

## 与 UE 5.3.2 的区别

两条路径共享「加权分簇 → 分组归约 → 重分簇 → 层次剔除」的骨架。本项目面向几何构建实验和现有 Vulkan 渲染器；UE 的构建过程还为原生运行时准备顶点属性、压缩数据和流送资源。

| 环节 | BuildNaniteMesh | UE 5.3.2 静态网格路径 |
| --- | --- | --- |
| 构建输入 | 直接读取 OBJ 的位置与索引，保留原始坐标和绕序 | 从 Static Mesh 构建管线取得处理后的几何、顶点属性、材质分段和 Nanite 设置 |
| 分簇与分组 | 反向几何边邻接、低权重空间连边、METIS 递归二分；cluster 分组采用本项目的边权规则 | `ClusterTriangles` / `PartitionStrict` 同样走递归二分；`BuildDAG` 使用 UE 的外部边、空间连边和兄弟 cluster 权重规则 |
| 网格简化 | 纯位置 QEM，显式保护拓扑和跨组边界；达到有效缩减时才接受新一级 | `FCluster::Simplify` 使用属性加权的 QEM；`DAGReduce` 采用 UE 的三角形预算、缩减重试和根组处理 |
| LOD 误差 | 子级最大误差加本次位移估计，向上量化为 FP16；结合 Vulkan shader 的投影与阈值选择 cut | `DAGReduce` 在本次简化误差与子级误差间取最大值，随后由 UE 的运行时数据和投影规则驱动 LOD 选择 |
| 编码与运行时 | 直接写入 `float3` 位置、局部索引和独立 BVH，供 Vulkan 端全页常驻读取 | `Encode` 完成位置量化、原生压缩页、层次数据与页依赖，供 UE 的流送和 fixup 路径使用 |

## 如何进一步与 UE 对齐

先确定要比较的结果，再选择对应的对齐深度。**想让画面和 LOD 表现接近，就先比较 cut；想让每个 cluster 的三角形都一致，就先比较构建中间结果；想让 UE 直接加载，则单独实现原生编码层。**

1. **渲染行为对齐。** 固定同一份构建输入、实例变换、相机、分辨率和剔除条件，先用 Mip 0 比较几何与绕序，再扫描近景、过渡区和远景。记录各距离的三角形数量、轮廓和混合 LOD 边界。若要复现 UE 的切换距离，逐项比对简化误差、误差传播、LOD 球、数值舍入和 shader 投影判定；阈值附近单独测试。
2. **构建结果对齐。** 从 UE 导出真正进入 Nanite Builder 的输入快照，固定坐标、索引与面顺序、法线/UV/顶点色、材质分段和 Nanite 设置。然后依次比较三角形邻接与权重、Mip 0 的 cluster 成员、每级分组、锁边、折叠结果及父子替换关系。分区差异优先检查空间连边、兄弟 cluster 边权、METIS 版本与参数、输入顺序和平局规则；简化差异再对照属性权重、预算和重试策略。
3. **原生格式与字节对齐。** 以固定的 UE 5.3.2 构建配置为基线，将位置量化、属性与索引压缩、页分配、层次打包、页依赖和 fixup 作为独立编码层。先用目标 UE 运行时验证读取、剔除与流送；需要逐字节比较时，再固定排序、浮点行为和并行归约顺序，并在各阶段快照一致后比较最终文件。对现有 Vulkan 文件做回归时，优先比较解码几何和实际 cut，同时记录 cluster 数、页数和文件大小，定位容量或布局变化。

## 构建与导出

在 `BuildNaniteMesh` 目录下运行。Windows 下使用 **Visual Studio 2022 的 C++ 工具链**和 **CMake 3.24+**，默认构建下载带归档哈希校验的 METIS 5.1.0。这份源码包含构建库和 CLI；测试、校验脚本与样例模型保留在原始工程。使用时将命令中的 `C:\path\to\mesh.obj` 换成自己的三角化 OBJ 路径。

```powershell
cmake --preset msvc-x64
cmake --build --preset release
.\build\msvc-x64\Release\nanite_build.exe "C:\path\to\mesh.obj" --out .\out\demo\mesh.nanitemesh
```

导出生成单个自描述的 `out/demo/mesh.nanitemesh` 文件（若 `--out` 未带 `.nanitemesh` 后缀会自动补全）。重新导出时请选择新的输出路径，以防误覆写已有文件。

- `--mip0-only`：只导出最细级，适合核对几何、绕序和基础渲染。
- `--no-bvh-lod-prune`：保留完整 LOD DAG，关闭 BVH 内部的提前 LOD 剔除，适合与默认导出比较选中的 cluster 集合。
- **配合 [NaniteWithVulkan](https://github.com/usingnamespce/NaniteWithVulkan) 渲染**：将导出的 `<name>.nanitemesh` 放置到 `NaniteWithVulkan/resource/` 目录下，使用命令行参数 `--mesh resource/<name>.nanitemesh`（例如 `--mesh resource/bun.nanitemesh` 或 `--mesh resource/dragon.nanitemesh`）直接渲染。

### 关于 LOD Error 与 UE 原生构建的差异说明

在本构建器中，每次简化的 LOD 切换阈值采用 **「子级最大误差 + 本次归约的顶点轨迹位移估计」** 并向上舍入为 FP16（保守上界），而 UE5 原生构建路径使用的是 **垂直于原始表面的 QEM 二次误差**。

因此，对于高曲率或密集曲面网格（例如 Stanford Bunny、Stanford Dragon），本构建器导出的相对 LOD 误差通常比 UE5 原生导出大 **20 ~ 80 倍**：
- 在 `LOD Error = 1.0 px` 时，模型会更保守地保持在 Mip 0，需要把相机拉得很远才会触发降级；
- 在配合 `NaniteWithVulkan` 观察近中距离的多级 LOD / Cluster 切换时，建议将渲染器的 **`LOD Error (px)` 调至 `8.0 ~ 16.0`**（`NaniteWithVulkan` 已将默认值设为 `10.0 px`，并支持在 ImGui 中实时调节至 `32.0 px`）。
