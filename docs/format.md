# 仅含顶点位置的 Nanite 文件格式

这套交换格式供教程配套的 `NaniteWithVulkan` 渲染器读取；UE 原生运行时则使用压缩的 Nanite 页。所有标量均按小端序存储，`float32` 和 `float16` 采用 IEEE 浮点表示。序列化时按字段紧密写入，不包含结构体的填充字节。

## `.nanitemesh`

- **文件头**：先写 `u32 pageCount`，随后是 `pageCount` 个 `u32` 绝对偏移量，以文件起点为基准。
- **每页**：先写 `u32 clusterCount`，随后是 `clusterCount` 个 `u32` 相对偏移量。偏移以 cluster 偏移表末尾为基准，第一个偏移量为 `0`。
- **每个 cluster**：依次写 `u32 indexOffset`（以当前 cluster 的起点为基准）、`u32 indexCount`、`float4` LOD 球（`xyz` 为球心，`w` 为半径）、`half lodError` 和 `half edgeLength`。头部共 28 字节，之后是紧密排列的 `float3` 顶点位置，再之后是按三角形排列的局部 `u32` 索引。
- **容量与边长**：最多 65,536 页，每页最多 256 个 cluster，每个 cluster 最多 128 个三角形和 256 个顶点。文件级偏移和 cluster 的偏移都必须能用 `u32` 表示。`edgeLength` 记录 cluster 最长边的长度，使用模型空间单位；Mip 0 沿用 UE 的负号约定，shader 取其绝对值来选择硬件或软件光栅化路径。

## `.bvh`

根节点的索引为 `0`，文件从根节点开始，直接存放节点数据。每个节点占 208 字节，由以下四个数组组成，每个数组包含四个槽位：

| 节点内起始偏移（字节） | 每个槽位的字段 |
| --- | --- |
| 0 | `float4` LOD 球 |
| 64 | `float3` AABB 中心、`half minLodError`、`half maxParentLodError` |
| 128 | `float3` AABB 半尺寸、`u32 childReference` |
| 192 | `u32 tag` |

`tag=0` 表示空槽位；`tag=0xffffffff` 表示内部节点，此时 `childReference` 是子节点索引。对叶槽位，`tag` 编码为 `(mip << 9) | count`，其中 `mip` 的取值范围为 `[0,31]`；`childReference` 编码为 `(page << 8) | firstCluster`，指向同一页内一段连续的 cluster。AABB 半尺寸相对于已序列化的中心向外舍入，以保持包围范围。

若根节点只有一个 Mip 0 叶槽位，则 `minLodError=-1`、`maxParentLodError=+inf`，对应 cluster 的 `lodError=0`，使开启或关闭 LOD 时都能选中这份几何。`minLodError` 保留在文件中；当前 Vulkan shader 的遍历判定使用 `maxParentLodError`。

Vulkan 工程的对应读取和使用位置：`src/nanite/NaniteAsset.cpp`、`shader/common.glsl`、`shader/bvh_node_cull.comp`、`shader/cluster_cull.comp`、`shader/sw_rasterize.comp`。

## 命令行工具行为

OBJ 支持正索引和相对负索引。工具校验面上的纹理坐标和法线索引，导出几何时写入顶点位置和局部索引。每个位置必须由三个有限数值分量组成；输入包含非三角面或退化三角形时，工具会报错。工具保留对象空间坐标和三角形绕序，先在内存中生成两份文件的字节数据，再写入磁盘。请选用新的输出前缀；对应文件对中任一文件已存在时会报错。

一次 LOD 切换中，所有粗级替换 cluster 与被替换细级组的 BVH 叶槽位共用同一个序列化 LOD 球和一个有限、为正的 FP16 阈值。`projectedScale <= threshold` 时，shader 允许访问细级组；`projectedScale > threshold` 时，shader 才绘制对应的粗级替换 cluster。这两条判定在阈值处互补。终止组的父级阈值为 `+inf`。BVH 内部槽位只有在所有后代共用同一个 LOD 球、且可聚合出有限阈值时才使用有限阈值；其余情况写入 `+inf`，跳过该槽位的提前 LOD 剔除。
