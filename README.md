# BuildNaniteMesh

BuildNaniteMesh 是一个独立的 C++20 Nanite 网格离线构建器，可将三角化 OBJ 模型编译为单个自描述的 `.nanitemesh`（v1）容器文件（含 80 字节文件头、四叉 BVH 剔除树与分页 Cluster 几何数据），供配套的 Vulkan 渲染器 [NaniteWithVulkan](https://github.com/usingnamespce/NaniteWithVulkan) 直接加载渲染。

算法设计参考 UE 5.3.2 的静态网格 Nanite 构建路径：
- 核心原理解析与代码导读见 [LEARN.md](LEARN.md)
- 各阶段算法与 UE 5.3.2 的详细对照见 [UE 5.3.2 算法对照](docs/ue532-algorithm.md)
- `.nanitemesh` (v1) 二进制布局见 [文件格式说明](docs/format.md)

## 构建流程

```text
三角化 OBJ → 三角形邻接图 → Mip 0 Clusters
                                ↓
                     分组 → 简化 → 重分簇（逐级迭代）
                                ↓
                   LOD DAG → 分页 + 分级四叉 BVH → 单文件 .nanitemesh
```

1. **网格加载**（[`app/obj.cpp`](app/obj.cpp)、[`src/build.cpp`](src/build.cpp)）：校验三角面与索引，保留对象空间坐标和原始绕序；Mip 0 保留输入的完整几何。
2. **Mip 0 分簇**（[`src/partition.cpp`](src/partition.cpp)）：按反向几何边建立加权三角形邻接图，并沿 Morton 序补充低权重空间连边；使用 METIS 递归二分，每个 cluster 最多 **128 个三角形、256 个顶点**，打包时重映射为局部顶点索引。
3. **逐级归约**（[`src/dag.cpp`](src/dag.cpp)、[`src/simplify.cpp`](src/simplify.cpp)）：按共享边与空间邻近性将同级 cluster 分组（每组上限 32 个）。组内焊接顶点并锁定跨组边界与接触点，通过纯位置 QEM 边折叠将三角形数缩减约一半后重新分簇生成上一级 mip；无法有效归约的组作为终止组保留，并继续参与邻组边界锁定。
4. **LOD DAG 与误差记录**（[`src/dag.cpp`](src/dag.cpp)）：一次归约对应多对多的父子 cluster 替换关系，同次归约生成的粗 cluster 共享一个 LOD 球和切换阈值。阈值取「子级最大误差 + 本轮顶点轨迹最大位移」，向上舍入为 FP16。边界锁定保证相邻组可独立选择不同 mip 级别而不产生裂缝。
5. **分页、建树与打包**（[`src/layout.cpp`](src/layout.cpp)、[`src/format.cpp`](src/format.cpp)）：按 64 KiB 预算将组拆分为页内连续的 cluster 范围作为叶节点；按 mip 分桶，每桶独立构建四叉空间 BVH（预分配完全四叉子树容量 + 三轴 AABB 表面积最优二分），最后按 mip 顺序合并到同一棵顶层树（未填满的 mip 根节点直接提升其子项）。内部节点在所有后代共享同一 LOD 球且阈值有限时聚合有限阈值用于提前剔除。最终合并输出为单个 `.nanitemesh` (v1) 文件。

> **DAG 决定哪些 cluster 成组替换，BVH 决定如何快速遍历与剔除。** 渲染器读取同一 `.nanitemesh` 文件后，在视锥/HZB 剔除的同时根据 LOD 球与阈值选出一组覆盖整张网格的 cluster（LOD cut），同一帧可无缝混用多级 mip。

## 与 UE 5.3.2 的主要差异

两者共享「加权分簇 → 分组归约 → 重分簇 → 分级四叉 BVH」的核心骨架，差异主要集中在几何属性简化与运行时数据编码上：

| 环节 | BuildNaniteMesh | UE 5.3.2 静态网格路径 |
| --- | --- | --- |
| 构建输入 | 直接读取 OBJ 位置与三角形索引 | Static Mesh 管线的几何、法线/UV/顶点色、材质分段与 Nanite 设置 |
| 分簇与分组 | 反向边 + Morton 空间补边 + METIS 二分；cluster 分组不区分兄弟关系 | 同样使用 METIS 递归二分；`BuildDAG` 对同源兄弟 cluster 使用独立边权 |
| 网格简化 | 纯位置 QEM，单轮约 50% 缩减并保护拓扑与跨组边界 | 属性加权 QEM；`DAGReduce` 按目标父簇预算分配缩减量，超预算时重试 |
| LOD 误差 | `子级最大误差 + 本轮最大轨迹位移`，向上舍入为 FP16 | `max(子级最大误差, 本轮 quadric 误差平方根)` |
| BVH 构建 | 按 mip 分桶独立建四叉树 + 顶层合并；内部节点仅在共享同一 LOD 球时做 LOD 剔除 | 同样按 mip 分桶建四叉树 + 顶层合并；内部节点用父球包围子球并聚合误差区间 |
| 编码与加载 | 单文件 `.nanitemesh` (v1)，直接存储 `float3` 位置、局部 `u32` 索引与 BVH，全页常驻 | 位置与属性量化压缩、常驻根页 + 流送页、页依赖与 fixup 表 |

## 构建与使用

环境要求：**CMake 3.24+**、**Visual Studio 2022 C++ 工具链**（默认自动拉取并校验 METIS 5.1.0 源码，无需依赖 UE 或 Vulkan SDK）。

```powershell
cmake --preset msvc-x64
cmake --build --preset release
.\build\msvc-x64\Release\nanite_build.exe "C:\path\to\mesh.obj" --out .\out\demo\mesh.nanitemesh
```

导出的单个文件为 `out/demo/mesh.nanitemesh`（若 `--out` 未带 `.nanitemesh` 后缀会自动补全）。

常用选项：
- `--mip0-only`：仅导出 Mip 0，用于核对基础几何、绕序与渲染管线。
- `--no-bvh-lod-prune`：保留完整 LOD DAG，禁用 BVH 内部节点的提前 LOD 剔除，用于对照验证剔除正确性。

### 配合 NaniteWithVulkan 渲染

将导出的 `<name>.nanitemesh` 放到 `NaniteWithVulkan/resource/` 目录下，通过命令行指定模型即可渲染：

```powershell
NaniteWithVulkan.exe --mesh resource/<name>.nanitemesh
```

### 关于 LOD Error 与 UE 原生构建的差异

本构建器的 LOD 切换阈值采用 **「子级最大误差 + 本轮顶点轨迹最大位移」** 并向上舍入为 FP16（保守上界），而 UE5 原生路径使用 **垂直于原始表面的 QEM 二次误差**。

因此对于高曲率或密集曲面模型（如 Stanford Bunny、Stanford Dragon），本构建器导出的相对 LOD 误差通常比 UE5 原生导出大 **20 ~ 80 倍**：
- 在 `LOD Error = 1.0 px` 下，模型会较保守地停留在 Mip 0，需拉远相机才会切换；
- 在 [NaniteWithVulkan](https://github.com/usingnamespce/NaniteWithVulkan) 中观察近中距离的多级 LOD 切换时，建议将 **`LOD Error (px)` 设为 `8.0 ~ 16.0`**（渲染器默认值已设为 `10.0 px`，并支持在 ImGui 中实时调至 `32.0 px`）。

## License

本项目采用 [MIT License](LICENSE) 开源。
