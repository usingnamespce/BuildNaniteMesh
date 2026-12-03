# 单文件 `.nanitemesh` (v1) 二进制格式规范

本格式将层次剔除数据（BVH）与分页几何数据（ClusterPageData）合并为单一、自描述的 `.nanitemesh` 容器文件，供配套渲染器 [NaniteWithVulkan](https://github.com/usingnamespce/NaniteWithVulkan) 直接读取。

所有标量按小端序存储，`float32` 与 `float16` 采用 IEEE 浮点表示，各段起始地址按 16 字节对齐。

## 总体布局

```text
Offset 0                       : NaniteFileHeader (80 bytes)
Offset 80 (bvhOffset)          : Section 1 — BVH / Hierarchy Payload (nodeCount * 208 bytes)
Offset 80 + bvhSizeBytes       : Section 2 — Cluster Page Payload (pageDataSizeBytes bytes)
```

## 文件头（80 字节）

| 偏移（字节） | 字段 | 类型 | 说明 |
| :--- | :--- | :--- | :--- |
| `0` | `magic` | `u32` | 魔数 `0x4D4E414E`（ASCII `"NANM"`） |
| `4` | `version` | `u32` | 版本号 `1` |
| `8` | `flags` | `u32` | bit 0：`1` = CCW 外法线，`0` = CW 外法线；高位预留 |
| `12` | `maxBvhDepth` | `u32` | 预计算的 BVH 最大深度（根节点为 0） |
| `16` | `bvhOffset` | `u32` | BVH 段起始字节偏移（`= 80`） |
| `20` | `bvhSizeBytes` | `u32` | BVH 段字节长度（`= nodeCount * 208`） |
| `24` | `pageDataOffset` | `u32` | ClusterPageData 段起始字节偏移（`= 80 + bvhSizeBytes`） |
| `28` | `pageDataSizeBytes` | `u32` | ClusterPageData 段字节长度 |
| `32` | `nodeCount` | `u32` | BVH 节点数 |
| `36` | `pageCount` | `u32` | Cluster Page 数量 |
| `40` | `clusterCount` | `u32` | 总 Cluster 数量 |
| `44` | `reserved0` | `u32` | `0`（预留） |
| `48` | `boundsMin[3]` | `float3` | 局部空间 AABB 最小角点 |
| `60` | `reserved1` | `u32` | `0`（对齐填充） |
| `64` | `boundsMax[3]` | `float3` | 局部空间 AABB 最大角点 |
| `76` | `reserved2` | `u32` | `0`（对齐填充） |

## Section 1：BVH / Hierarchy Payload

根节点索引为 `0`，连续存放 `nodeCount` 个 208 字节节点（208 = 13 × 16，天然 16 字节对齐）。每个节点由四个 4 槽位数组组成：

| 节点内偏移（字节） | 每个槽位的字段 |
| :--- | :--- |
| `0` | `float4` LOD 球 |
| `64` | `float3` AABB 中心、`half minLodError`、`half maxParentLodError` |
| `128` | `float3` AABB 半尺寸、`u32 childReference` |
| `192` | `u32 tag` |

- `tag = 0` 表示空槽位；`tag = 0xffffffff` 表示内部节点，此时 `childReference` 是子节点索引。
- 叶槽位 `tag = (mip << 9) | count`（`mip ∈ [0, 31]`），`childReference = (page << 8) | firstCluster`。

## Section 2：Cluster Page Payload

该段内所有偏移量均**以 `pageDataOffset`（段起点）为基准**，可直接整段上传至 GPU `ClusterPageData` SSBO：

- **段头**：`u32 pageCount`，随后是 `pageCount` 个 `u32` 段内偏移量。
- **每页**：`u32 clusterCount`，随后是 `clusterCount` 个 `u32` 相对偏移量（以 cluster 偏移表末尾为基准，首个为 `0`）。
- **每个 cluster**：28 字节头（`u32 indexOffset`、`u32 indexCount`、`float4` LOD 球、`half lodError`、`half edgeLength`），后接紧密排列的 `float3` 局部顶点位置与按三角形排列的局部 `u32` 索引。
- **容量限制**：最多 65,536 页、每页最多 256 cluster、每 cluster 最多 128 三角形 / 256 顶点；Mip 0 的 `edgeLength` 沿用 UE 负号约定。
