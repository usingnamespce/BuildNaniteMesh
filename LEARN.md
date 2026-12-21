# BuildNaniteMesh 原理解析与代码导读

本文从宏观层面梳理 **BuildNaniteMesh** 的核心数据结构与离线构建流程，帮助配合源码快速理解 Nanite 的 Cluster 分簇、LOD DAG 构建与四叉 BVH 组织方式。配套的 Vulkan 运行时渲染器请参见 [NaniteWithVulkan](https://github.com/usingnamespce/NaniteWithVulkan)。

推荐前置学习资料：
- [22.GPU驱动的几何管线-nanite (Part 1) | GAMES104-现代游戏引擎：从入门到实践](https://www.bilibili.com/video/BV1Et4y1P7ro?spm_id_from=333.788.videopod.sections&vd_source=4e552d2c3da54da1d38cfc12873d97f0)

## 为什么需要 Nanite Mesh

nanite 技术，核心我认为其实就是一种新的 LOD 解决方案。传统的 LOD 是针对单个 mesh 存在的，进行视锥剔除与遮挡剔除时，单个 mesh 的粒度太粗糙。试想一下，当一个很大的 mesh 只有一点点三角形出现在了视锥体中，视锥剔除就会失败，这个超大的 mesh 也会走一遍光栅化流程。对于遮挡剔除也是一样的，很大部分的三角形都被遮挡了，但是只露出了一点，这个 mesh 也会走一遍光栅化流程。

nanite 不再以整个 mesh 作为 pipeline 的最小单位，而是用 cluster（在 LOD 简化和切换层面则是 cluster group）。一个 cluster 最多拥有 128 个三角形，遮挡剔除与视锥剔除都是以 cluster 为基本单位进行的，这样下来，粒度变细了，自然就支持更精细的 mesh。表现在渲染中，一个 mesh 的不同位置有不同的精度，看不到的 cluster 也会被剔除。

![image.png](https://mustard-1318315187.cos.ap-chengdu.myqcloud.com/pic/20261214144123883.png)

nanite 技术的核心阶段有两个：一个是离线生成 nanite mesh，一个是 runtime 时，加载 nanite mesh 数据进行渲染。

为什么要生成专门的 nanite mesh？上面提到了 nanite 的最小单位为 cluster 而不是整个 mesh，所以传统的 fbx、obj 模型肯定不适用，它们只有离散的三角面，需要生成特有格式的 mesh。BuildNaniteMesh 这个项目就生成了一种自定义的格式文件：`.nanitemesh`，UE 不存在这个专有的文件，但是会将相关数据打包到 staticmesh 或 skeletalmesh 的 `.uasset` 文件中。`.nanitemesh` 参考了 UE 关于 nanite mesh 的数据格式。

## nanite mesh 数据结构解析

在介绍项目如何生成 `.nanitemesh` 文件之前，我想以我粗浅的知识解释一下 nanite mesh 到底是一种什么样的数据格式，以及为什么要这么设计。

前面提到视锥剔除、遮挡剔除和光栅化渲染的最小单位是 cluster，但在 **LOD 简化与无缝切换层面，最小单位是 cluster group**，即一组 cluster。为什么要这么设计，我的理解是以单个 cluster 为单位进行 LOD 简化和切换并非不行，但会带来一个严重的问题，cluster 之间的接缝问题。

不进行任何约束，LOD 简化会导致 cluster 的边界发生改变，原本紧密贴合的两个 cluster 之间会出现缝隙，这是一个很严重的问题。固然可以增加约束，固定 cluster 的边界不发生变化，但这又会带来新的问题，随着 LOD 层级逐渐变高，因为需要固定接缝不变，接缝的三角形数量会明显多于 cluster 内部的三角形。渲染时会出现很明显的 artifact（人眼对高频信息很敏感）。

![image.png](https://mustard-1318315187.cos.ap-chengdu.myqcloud.com/pic/20261214152129789.png)

nanite 用 cluster group 来解决这个问题。**LOD 简化的单位是 cluster group**，会固定这个 group 的边界不变。当该 LOD 层级的所有 group 简化完毕之后就形成了一个新的 mesh，然后又会将这个新的 mesh 进行分割与分组得到新的 cluster 与 cluster group。每个被简化的细 cluster group 会记录替换它的更粗一级的 clusters 作为 `parents`（在 LOD 树视角中，越粗的层级越靠近根节点，因此称为 parent），这样整个简化关系就形成了一个 DAG，有向无环图。

![cluster.drawio.png](https://mustard-1318315187.cos.ap-chengdu.myqcloud.com/pic/cluster.drawio.png)

这就是整个简化过程，我们得到了一个关于此 mesh 所有 clusters 的 DAG，本项目定义的数据格式如下：

```cpp
using Id = std::uint32_t;
using Ids = std::vector<Id>;

struct Reduction {
    Group inputs;
    Ids parents; // Empty only for an always-eligible terminal group.
};

struct Dag {
    std::vector<Cluster> clusters;
    std::vector<Reduction> reductions;
};

struct Group {
    Ids clusters; // Members being replaced. Each output cluster belongs to exactly one group.
    Sphere lod_bounds;
    std::uint16_t min_error = half_minus_one;
    std::uint16_t max_parent_error = half_inf;
    Id mip = 0;
};
```

将我总结的图颠倒一下，就得到了王希老师的图：

![image.png](https://mustard-1318315187.cos.ap-chengdu.myqcloud.com/pic/20261214163317484.png)

注意 parents 是一个 ID 的数组，我们并没有抽象 group id 这个东西，所以 group id 其实就是 clusters 的 id 数组，这就是为什么王希老师的图，一个 cluster 有多条边。

UE 简化 cluster group 的算法是 QEM 算法，Games102 课上讲过这个算法，核心思路是边收缩，每次选择一条收缩代价最小的边，将其变成一个点，然后更新收缩代价，重复此过程直到达到预期要求。

在简化 cluster group 时，UE 会同步计算一个 LOD Error，用来衡量这一级简化引入的视觉误差。它来源于 UE 扩展版 QEM 的最大合并误差（不仅包含几何位置偏差，还按权重计入了法线、UV、顶点色等属性误差以及边界惩罚），开平方换回模型尺度后再与子级误差取 `max`。这个值会与 runtime 配合使用，将其投影到屏幕上从而决定应该选择哪一级的 LOD。`BuildNaniteMesh` 为了实现简单，只做了纯位置 QEM，并用折叠过程中的顶点轨迹位移来估算 LOD Error，虽然数值尺度与 UE 不同，但是不会影响整个 nanite 思路。

有了 cluster group 的 LOD Error，运行时其实就已经掌握了决定该 cluster group 是否渲染的核心静态几何参数。渲染器只需要实时算出一个与当前相机相关的屏幕空间误差尺度，把 LOD Error 投影成屏幕空间像素误差后，与阈值 `threshold` 比较：如果某一级的误差投影到屏幕上已经小到可以接受，而更粗一级的误差仍然太大，那么这一组就正好处在当前视角的 LOD cut 上，应当被渲染。

- Render: `ParentProjectedError > threshold && ClusterProjectedError <= threshold`
- Cull: `ParentProjectedError <= threshold || ClusterProjectedError > threshold`

所以你可以发现，cluster group 的选择无需真的去遍历这个 DAG，所有 cluster 的选择是可以同时进行的，很简单的思路就是用 compute shader 进行同时计算，这是可行的。

但这会带来性能问题，游戏世界中有非常非常多的 mesh，这就会生成非常多的 cluster group，即使使用 compute shader 同时进行选择，耗时也是非常夸张的。

所以又用到了一个优化策略，使用 bvh 将所有 cluster group 组织起来。**bvh 树的叶子节点才是真正的 cluster group，内部节点只是一个更大的包围盒，并不对应实际的 cluster group**。

要额外注意上面我加粗的话！要额外注意上面我加粗的话！要额外注意上面我加粗的话！

很长一段时间我将这个 bvh 的层级结构与 mesh 的 LOD 划分扯上了关系，但其实这两者之间没有必然联系。中间的节点会存储一个更大的包围盒与 LOD Error，运行时会根据这些参数进行剔除，从而非常快速地将大片 cluster group 排除掉，仅此而已。

> 但查阅 UE 源码，你会发现 bvh 树的构建与 LOD 会有关系，但这属于优化手段，你将 cluster group 拍平，完全不管 LOD 构建 BVH 也是可行的，详情请见后文。

到此 nanite mesh 的数据结构已经出来了，一个 bvh 存储 cluster group 的指针（从哪里找到真实的 cluster group 数据），一个 cluster group 数据存放地。

`.nanitemesh` 数据结构见：[docs/format.md](docs/format.md)

## 整体流程概览

整个 build 流程可以分为下面几个阶段：

![build.drawio.png](https://mustard-1318315187.cos.ap-chengdu.myqcloud.com/pic/build.drawio.png)

build 的调用函数为 `build.cpp`：`BuildResult build(const Mesh& mesh, BuildSettings settings)`

## LOD 0 Cluster 切分

对应：`auto clusters = cluster_mesh(mesh, settings.locality_links);`

`cluster_mesh` 这个函数主要的作用就是对 mesh 进行 cluster 切分，后续构建 DAG 的时候还会调用。

内部首先会通过 `geometric_ids` 函数把**坐标完全相同的顶点**映射到同一 ID：

```cpp
Ids ids = geometric_ids(mesh.positions);
```

随后遍历 mesh 的所有三角形，建立**三角形邻接表**，注意是三角形邻接表，不是边的邻接表：

```cpp
Graph graph(mesh.triangles.size());
std::map<Edge, Ids> directed;
std::vector<Position> centers;
centers.reserve(mesh.triangles.size());
for (Id i = 0; i < mesh.triangles.size(); ++i) {
    auto t = mesh.triangles[i];
    Position center{};
    for (unsigned e = 0; e < 3; ++e) {
        const Edge edge{ids[t[e]], ids[t[(e + 1) % 3]]};
        const auto other = directed.find({edge[1], edge[0]});
        if (other != directed.end()) for (auto j : other->second) join(graph, i, j, 260);
        directed[edge].push_back(i);
        center[e] = static_cast<float>((double(mesh.positions[t[0]][e]) + mesh.positions[t[1]][e] + mesh.positions[t[2]][e]) / 3);
    }
    centers.push_back(center);
}
if (locality_links) add_locality(graph, centers);
```

- `graph[i]`：第 `i` 个三角形的邻接表
- `graph[i][j]`：三角形 `i` 和 `j` 之间的边权重

`join` 函数同时更新 `graph[i][j]` 和 `graph[j][i]`，对于拥有共享边的三角形，会赋予权重 260。两个三角形权重越高，后续进行切分时，越不容易将它们放在不同的 cluster。

`add_locality(graph, centers)` 则是为三角形之间增加一条弱边：对于那些空间位置离得很近的三角形，为它们增加一个权重为 1 的弱边。内部逻辑是通过对三角形进行 Morton 编码。

> Morton 编码（Z-order 曲线）把一个空间坐标 `(x, y, z)` 变成一个整数，其核心性质是保局部性——空间上相邻的点，编码后的整数也大概率相邻。因此按 Morton 顺序排序后，只需连接相邻项就能低成本建立空间弱边。

随后就是核心的切分逻辑：

```cpp
std::vector<Ids> ranges = partition(graph, max_triangles - 4, max_triangles, mesh.triangles);
```

内部通过递归调用 `split` 函数对 mesh 进行切分，切分的核心逻辑依靠外部库 `METIS` 进行（UE 也是）：

```text
split(ids):
    if fits(ids)：收下这一组，返回
    否则：取出当前子图，切成 a 和 b
    split(a)
    split(b)
```

切分过程主要使用到了两个核心参数：

```cpp
Partitioner
{
	unsigned target_, cap_;
}
```

- `cap_ = 128`：决定要不要继续切。当前组超过 128 个三角形就必须切；不超过 128 个，还要满足不同顶点索引数不超过 256。
- `target_ = 126`：由 `partition()` 内部取 `(124 + 128) / 2` 得到，决定这一刀大致按什么比例切。如果当前组有 380 个三角形，按每组约 126 个估算，大约需要 3 个最终 cluster。所以这一刀让 METIS 尝试按 1:2 切，给两边分别留出约 1 组和 2 组的量。

回到 `cluster_mesh` 主流程，将需要合并到一起的 face ids 变成真正的 cluster。

```cpp
for (const auto& faces : ranges) result.push_back(make_cluster(mesh, faces));
```

## 构建 LOD DAG

`cluster_mesh()` 已经把原始网格切成了 LOD 0 的一批 cluster，但还没有生成任何粗一级的几何。接下来的 `build_dag()` 主要做两件事：生成更粗的 cluster，并记录每批粗 cluster 能替换哪批细 cluster，也就是构建 cluster 的 DAG 关系。

```cpp
Dag dag = build_dag(std::move(clusters), settings.locality_links);
```

再来回顾一下核心的数据结构：

```cpp
struct Reduction {
    Group inputs;
    Ids parents; // Empty only for an always-eligible terminal group.
};

struct Dag {
    std::vector<Cluster> clusters;
    std::vector<Reduction> reductions;
};

struct Group {
    Ids clusters; // Members being replaced. Each output cluster belongs to exactly one group.
    Sphere lod_bounds;
    std::uint16_t min_error = half_minus_one;
    std::uint16_t max_parent_error = half_inf;
    Id mip = 0;
};
```

- `Dag.clusters` 一开始装的是 `cluster_mesh()` 生成的 LOD 0 cluster。以后每生成一个粗 cluster，就追加到末尾，旧的细 cluster 不会被覆盖或删除。
- `Dag.reductions`：按组记录替换关系，每条 `Reduction` 记录的是一组输入及其粗版本
	- `Reduction.inputs.clusters`：这次简化的输入 cluster ID，也就是被替换的 cluster group。
	- `Reduction.parents`：这次简化生成的粗 cluster ID。虽然叫 `parents`，它不是给每个输入各指定一个父节点，而是整组输出（新的 clusters）共同替换整组输入（旧的 cluster group）。如果它为空，表示这是个终止组，没有更粗的替代版本。

比如：

| 记录  | `inputs.mip` | `inputs.clusters` | `parents` |
| --- | ------------ | ----------------- | --------- |
| 0   | 0            | `[0, 1, 2, 3]`    | `[4, 5]`  |
| 1   | 1            | `[4, 5]`          | `[6]`     |
| 2   | 2            | `[6]`             | `[]`      |

可以理解为：`[4, 5]` 可以一起替换 `[0, 1, 2, 3]`；`[6]` 又可以替换 `[4, 5]`；`[6]` 没有更粗的替代版本。

下面回到 `build_dag` 函数，先来看两个核心临时变量的含义：

```cpp
Ids level(dag.clusters.size());
std::iota(level.begin(), level.end(), 0u);
Ids terminals;
```

`level` 和 `terminals` 存的都是 `dag.clusters` 里的 ID，区别在于：`level` 是这一轮还要尝试简化的 cluster（初始为 LOD 0 所有的 clusters）；`terminals` 是已经停止简化、但仍需参与边界保护的 cluster。

假设 LOD 0 有 40 个 cluster，这一轮分成 A、B 两组

```text
A 组 [0..15]  → 没能生成粗版本 → 放入 terminals
B 组 [16..39] → 生成 [40, 41]  → 放入 level

下一轮：
level     = [40, 41]   // 只尝试继续简化 B 的粗版本
terminals = [0..15]    // A 不再简化，但它仍然可能是 B 的邻居
```

为什么需要 `terminals` ？简化过程需要固定 cluster group 边界不变，还在简化过程中的 clusters 会自然的增加约束，但那些已经完成简化的 cluster 也可能与需要简化的 cluster 存在共享边或顶点，需要单独记录，后续会加入约束，避免简化结果出现裂缝。

接下来就是一个大的 for 循环不断简化 cluster 并构建 DAG 了：

```cpp
for (Id mip = 0; !level.empty(); ++mip){}
```

### groups_for

首先是将 cluster 进行分组，形成 cluster group，这个就是后续 LOD 简化与切换的最小单位。

```cpp
std::vector<Ids> groups = groups_for(dag.clusters, level, locality_links);
```

这个函数的内部逻辑与 `cluster_mesh` 比较相似，建一张 cluster 邻接图，依据邻接关系增加 cluster 之间的权重，随后使用 AABB 包围盒建立 Morton 弱边，最后使用 `partition` 函数进行切分分组。

| 函数               | 图里的节点                  | 分组结果作用             |
| ---------------- | ---------------------- | ------------------ |
| `cluster_mesh()` | 三角形                    | 一组三角形打包成一个 cluster |
| `groups_for()`   | 当前 LOD 需要简化的所有 cluster | 一组 cluster 合并后一起简化 |

### ownership

随后使用 `Ownership` 建立一个反向查找表：给定一条网格边，或者一个顶点位置，查出有哪些 cluster group 用到了它。这是为了方便后续确定哪些边、点需要被固定，在简化过程中不移动。

```cpp
Ownership owners = ownership(dag.clusters, groups, terminals);
```

```cpp
struct Ownership {
    // Segment coverage of the active frontier. Repeated directed/nonmanifold edges are retained as locks.
    std::map<Segment, std::set<Id>> owners;
    std::map<Position, std::set<Id>> vertex_owners;
};
```

| 成员              | 键               | 值                           |
| --------------- | --------------- | --------------------------- |
| `owners`        | 无向线段，用两个端点的坐标表示 | 哪些 cluster group 的三角形用到了这条边 |
| `vertex_owners` | 顶点坐标            | 哪些 cluster group 用到了这个位置    |

### 遍历 cluster group

回到主流程，随后就是一个循环遍历所有 cluster group：

```cpp
for (auto& ids : groups){}
```

对于每一个 cluster group 都需要新建一个 DAG 节点，然后设置它的基本参数：

```cpp
Reduction reduce;
auto& group = reduce.inputs;
group.clusters = std::move(ids);
group.mip = mip;
group.min_error = mip == 0 ? half_minus_one : half_inf;
group.lod_bounds = dag.clusters[group.clusters.front()].lod_bounds;
double child_error = 0;
for (auto id : group.clusters) {
    const auto& c = dag.clusters[id];
    group.lod_bounds = enclose(group.lod_bounds, c.lod_bounds);
    if (mip != 0) group.min_error = std::min(group.min_error, c.lod_error);
    child_error = std::max(child_error, double(half_value(c.lod_error)));
}
```

### 简化 cluster group

对于满足条件的 cluster group，会继续进行简化操作：

```cpp
if (mip < max_mip && group.clusters.size() > 1)
```

首先需要调用 `weld` 函数：

```cpp
// 返回 std::pair<Mesh, Edges>
const auto [merged, frozen] = weld(dag.clusters, group.clusters, owners);
```

`weld` 函数有两个作用：

- 将 cluster group 合并成一份网格（前面得到的是多个 cluster，简化算法要求将它们合成一份）
- 确定网格中的哪些边、点需要固定不动，需要使用 `ownership` 函数创建的反向查找表

随后就是真正的简化算法：

```cpp
Simplified simplified = simplify(merged, frozen, std::max<std::size_t>(1, merged.triangles.size()/2));
```

```cpp
struct Simplified {
    Mesh mesh;
    double movement = 0; // Length in original mesh units, not a quadric cost.
};
```

`simplify` 函数使用的是 UE 同款的 QEM 算法进行网格简化，论文：[Surface Simplification Using Quadric Error Metrics](http://mgarland.org/files/papers/quadrics.pdf)

算法的具体细节大家可以看论文，方法并不难。额外计算了一个 `movement` 量，代表本次简化产生的顶点位移估计，单位和输入坐标一样。这个值用于后续 LOD Error 的计算。注意这不是 QEM 代价，UE 计算 LOD Error 的方法也和本项目不一样。

网格简化完毕，随后先进行了 LOD Error 计算：

```cpp
const auto error = error_bits(child_error + simplified.movement);
```

然后就是对简化后的网格重新进行 cluster 切分：

```cpp
auto parents = cluster_mesh(simplified.mesh, locality_links);
```

只有同时满足：简化后三角形数确实减少、LOD 误差未溢出 FP16 以及重分簇后的父 cluster 数量不超过原组 cluster 数量时，才会接受这次归约，并依据切分后的 clusters 更新 DAG 节点属性、将新 clusters 放入下一轮 `level`。若不满足上述条件（或原组只剩 1 个 cluster / 已达 `max_mip`），则该组成为终止组，其成员会被放入 `terminals` 参与后续边界保护。到此 DAG 构建过程就结束了。

整个过程其实不难，循环终止条件是还存在需要简化的 cluster，即 level 数组不为空。首先对 level 数组内的 cluster 进行分组得到 cluster group，然后遍历所有 cluster group 进行简化得到新的 mesh，然后对简化后的新 mesh 重新进行 cluster 切分得到多个新的 clusters，新得到的 clusters 默认还需要进行简化会添加到 level 数组内。

## 分页与 BVH

### 杂谈

我们已经得到了关于 cluster group 的 DAG，一切需要的数据已经就绪了，剩下的就是将这个 DAG 翻译为 BVH 树与 Cluster Page 数据。这一步其实非常灵活，数据格式可以任意更改，只要你的渲染器能够识别就行。你也不需要像 UE 那样将 BVH 弄成四叉树，二叉树、八叉树也行。

前面我提到 BVH 树的构建与 LOD 层级没有任何关系，但是翻看项目最新的代码，你会发现，项目会先对不同 mip level 的 cluster group 单独建 BVH 树，最后再融合成一棵 BVH 树，所以最后的 BVH 树会在一定程度上反映 LOD 分布。这也是 UE 的做法。

但开始我构建 BVH 树的策略是这样的：

1. 造叶子：`layout()` 主循环把所有 cluster 按 group 装进页，每装出一段连续区间就生成一个 Slice，放进一维的 leaves 列表；
2. 造树：`make_node()` 把这个 Slice 列表按**空间排序**后四等分，递归填成 4 叉树节点，返回子树根索引。

注意上面的空间排序，这意味着我将不同 LOD 的 cluster group 混合了一起，完全没有管 cluster group 的 LOD 层级，但这其实没有影响最后的渲染结果。我将 BVH 构建策略更改为 UE 同款之后，甚至都没有改渲染器的代码。

至于 UE 为什么要采用这个策略构建 BVH，源码注释中其实提到了，大致意思为：粗级片段通常覆盖更大的范围，如果和细级混合建树，容易把父节点的包围盒和 LOD 剔除范围撑大，降低整棵子树被跳过的机会。所以这是一个优化策略，讲这么多还是想让大家明白，不要将 BVH 树与 LOD Cut 树弄混了，不然会陷入误区导致对 nanite 的剔除逻辑产生疑惑（也可能疑惑的只有我）。

### bvh 数据结构

先来理解 bvh 树的数据结构，BVH 一个 node 有 4 个 Slice。Slice 对应 UE 的结构体是：`FHierarchyNodeSlice`，它不存放真实的几何数据，存储的是一些描述信息。

```cpp
struct Slice {
    Sphere lod_bounds{};
    Box bounds{};
    std::uint16_t min_error = 0;
    std::uint16_t max_parent_error = 0;
    std::uint32_t ref = 0;
    std::uint32_t tag = 0;
};
```

bvh 在内存中的排版并不是真的树形结构，而是连续的 slice 数组，项目中对应的是：

```cpp
using Node = std::array<Slice, 4>;
std::vector<Node> nodes_;
```

父节点与子节点的连接关系，通过父节点存储子节点 node 数组的下标来表达。

Slice 依靠 tag 与 ref 有不同的含义：

| tag                | 类型             | ref 含义                                    |
| ------------------ | -------------- | ----------------------------------------- |
| `(mip << 9) \| count` | leaf slice     | `(page << 8) \| firstCluster`，页内一段连续 cluster |
| `0xffffffff`       | internal Slice | 子节点在 `nodes[]` 中的下标                       |
| `0`                | 空槽位            | 无                                         |

总结一下：

- 一个 Node 有 4 个槽位，每个槽位放一个 Slice；
- leaf Slice 指向页里的一段 cluster 数据；internal Slice 指向另一个 node；空 Slice 表示槽位未用；
- 渲染器遍历时只读 Slice 的 bounds / LOD 球 / 误差 / tag / ref 来决定是否剔除，真实数据需要使用**叶子节点**的 tag 与 ref 从具体 page 取 cluster。

![bvh.drawio.png](https://mustard-1318315187.cos.ap-chengdu.myqcloud.com/pic/bvh.drawio.png)

### 流程解析

接下来梳理一下现在的 bvh 构建与分页流程。

```cpp
layout(dag.clusters, groups, settings.bvh_lod_prune, mesh_bounds, ccw_outward)
```

分页存储逻辑不是特别重要，与 UE 差别有点大。UE 考虑了流式加载等等其它因素，逻辑要复杂很多，这里重点理解 bvh 树的构建过程就好。

先来看这几个临时变量的含义：

```cpp
std::vector<Page> pages(1);
std::vector<Slice> leaves;
MipBuckets buckets;
// using MipBuckets = std::array<Ids, max_mip + 1>;
```

- `pages`：页表，每页按顺序存放打包进来的 cluster ID
- `leaves`：leaf Slice 的扁平数组
- `buckets`：该 mip 的 leaf Slice 在 leaves 数组中的下标

首先是一个大循环遍历上个阶段生成的所有 cluster groups：

```cpp
for (const auto& group : groups){}
```

然后定义了一个临时变量：

```cpp
Slice* part = nullptr;
```

代表**当前正在填充的那个 leaf Slice 的指针**，这里需要区分一下 leaf Slice 引用的 clusters 和一个 cluster group 的区别。在大多情况下，一个 cluster group 对应一个 leaf Slice，但是需要考虑 page 跨页的情况，当装填 cluster group 的时候，发现剩余的 page 空间不够，会停止装填。新建一个 page，并将 cluster group 剩余的 clusters 装到下一页，这就会让一个 cluster group 对应多个 leaf slice。

接着就是遍历 cluster group 内部所有 cluster，将其放入 page：

```cpp
for (auto id : group.clusters) {
    if (id >= clusters.size() || packed[id]) throw std::logic_error("Invalid or repeated group member");
    packed[id] = true;
    const auto& mesh = clusters[id].mesh;
    const auto size = static_cast<Id>(4 + 28 + 12 * mesh.positions.size() + 12 * mesh.triangles.size());
    // 剩余 page 空间不足，需要新建分页，此时也会创建一个新的 leaf slice
    if (pages.back().size() == max_clusters_per_page || used + size > page_budget) {
        if (pages.size() == max_pages) throw std::overflow_error("Page count exceeds format");
        pages.emplace_back();
        used = 4;
        part = nullptr;
    }
    const auto bounds = box_of(mesh.positions);
    // 需要创建新的 leaf slice
    if (!part) {
        const auto address = static_cast<Id>(((pages.size() - 1) << 8) | pages.back().size());
        // 将 leaf slice 放入对应的 mip 桶中
        buckets[group.mip].push_back(static_cast<Id>(leaves.size()));
        leaves.push_back({group.lod_bounds, bounds, group.min_error, group.max_parent_error, address, group.mip << 9});
        part = &leaves.back();
    }
    part->bounds = unite(part->bounds, bounds);
    ++part->tag;// 增加 leaf slice 引用的 cluster 数量（count 占 tag 低 9 位）
    used += size;
    pages.back().push_back(id);
}
```

两个循环主要就是进行了分页，并创建了 leaf slice 放入对应的 mip 桶中。

bvh 构建由这行代码完成：

```cpp
const auto nodes = Hierarchy(leaves, prune).build(buckets);
```

### bvh 建树

Hierarchy 构造函数会初始化 item 数组：

```cpp
std::vector<BvhItem> items_;
struct BvhItem {
    Box bounds;
    std::array<Id, fanout> children{};
    std::size_t count = 0;
};
items_.reserve(leaves.size());
for (const auto& leaf : leaves) items_.push_back({leaf.bounds});
```

`items_` 是一个临时数组，装递归构树生成的 BvhItem，初始装的是所有 leaf slice 直接生成的叶子 BvhItem，所以 count = 0 的 BvhItem 就是叶子。

`build` 函数首先声明了一个临时变量：

```cpp
Ids entries;
```

`entries` 顾名思义，存储所有非空 mip 桶建树之后的顶层入口，这个顶层入口不一定是 mip 桶建树之后的根节点，当建树之后生成的 bvh 不是满的（满 4 叉分支或叶子节点），会将子节点直接装入 `entries`，这样做可以使最后生成的 bvh 树更紧凑。

```cpp
for (auto& bucket : buckets) {
    if (bucket.empty()) continue;
    const auto root = split(bucket, true);
    const auto& item = items_[root];
    if (item.count == 0 || item.count == fanout) {
        entries.push_back(root);
    } else {
        // A partially filled mip root does not need its own level.
        entries.insert(entries.end(), item.children.begin(), item.children.begin() + item.count);
    }
}
```

mip 桶建树的核心入口是 `split` 函数：

```cpp
Id split(std::span<Id> ids, bool spatial_sort) {
    if (ids.size() == 1) return ids.front();
    if (ids.size() <= fanout) return branch(ids);
    const auto sizes = child_sizes(ids.size());// 得到每个子节点应该装入的 bvhitem 数量，返回[1,1,4,4] 类似的数组。内部算法会保证生成一棵尽量填满的平衡 4 叉树：深度最小，且至多有一个内部节点没有填满 4 个子节点
    // 排序
    if (spatial_sort) {
        // Two binary splits produce the four buckets with the precomputed sizes.
        const auto middle = sizes[0] + sizes[1];
        sort_split(ids, middle);// 整体排序一次，分成两组
        sort_split(ids.first(middle), sizes[0]);// 左边部分再排序一次
        sort_split(ids.subspan(middle), sizes[2]);// 右边部分再排序一次
    }
    std::array<Id, fanout> children;
    std::size_t offset = 0;
    // 子节点递归建树
    for (std::size_t i = 0; i < fanout; ++i) {
        children[i] = split(ids.subspan(offset, sizes[i]), spatial_sort);
        offset += sizes[i];
    }
    // branch 内部生成 bvhitem 装入 items_ 数组，然后返回下标
    return branch(children);
}
```

`spatial_sort` 的逻辑为选择一个轴（比如 X），把 ids 按 X 中心排序，排序后，把前 `first_size` 个当成左边一组，剩下的当成右边一组。分别算并集 AABB 表面积，然后将两个表面积相加，得到这个轴的分数。X、Y、Z 三个轴都试一遍，选分数最小的轴，最后按那个轴排好序。

```cpp
void sort_split(std::span<Id> ids, std::size_t first_size) const {
	// 按轴排序
    const auto sort_axis = [&](unsigned axis) {
        std::sort(ids.begin(), ids.end(), [&](Id a, Id b) {
            const auto& aa = items_[a].bounds;
            const auto& bb = items_[b].bounds;
            const auto x = std::midpoint(aa.min[axis], aa.max[axis]);
            const auto y = std::midpoint(bb.min[axis], bb.max[axis]);
            return std::tie(x, a) < std::tie(y, b);
        });
    };
    unsigned best_axis = 0;
    double best_cost = 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
    	// 预排序并计算 cost
        sort_axis(axis);
        const auto cost = area(ids.first(first_size)) + area(ids.subspan(first_size));
        // 选择最佳的轴
        if (axis == 0 || cost < best_cost) {
            best_axis = axis;
            best_cost = cost;
        }
    }
    if (best_axis != 2) sort_axis(best_axis);
}
```

回到 `build` 函数，现在我们已经对所有 mip 桶进行了建树，并且找到了子树入口放入到了 `entries` 中，剩下的代码为：

```cpp
auto root = split(entries, false);
if (items_[root].count == 0) root = branch(entries);
emit(root); // Only reachable nodes are emitted, starting at index zero.
return std::move(nodes_);
```

又调用了一次 `split` 函数，将各个子树融合到了一起，注意这次传入的 `spatial_sort = false`，代表不用排序。

最后又执行了 `emit(root)` 逻辑，这一步是生成真正的 slice，前面我们在临时的 `items_` 上创建了 bvhitem，有了 bvh 树的节点引用关系，形成了树形结构。现在只需要从根节点出发，创建真正的 bvh 树即可。

```cpp
Id emit(Id item_id) {
    if (nodes_.size() == max_bvh_nodes)
        throw std::overflow_error("BVH exceeds renderer queue capacity for one instance");
    const auto id = static_cast<Id>(nodes_.size());
    nodes_.emplace_back();
    const auto& item = items_[item_id];
    for (std::size_t slot = 0; slot < item.count; ++slot) {
        const auto child = item.children[slot];
        if (items_[child].count == 0) {
            nodes_[id][slot] = leaves_[child];
        } else {
            const auto ref = emit(child);
            nodes_[id][slot] = internal(std::span(nodes_[ref]).first(items_[child].count),
                                        items_[child].bounds, ref, prune_);
        }
    }
    return id;
}
```

到此 bvh 建树的逻辑梳理完了，还剩的是 `encode` 过程，这一步与具体的文件格式有关，详细二进制布局可查阅 [docs/format.md](docs/format.md)。

## 参考资料

- **UE5 官方 SIGGRAPH 2021 分享**：Brian Karis, Rune Stubbe, Graham Wihlidal — [*A Deep Dive into Nanite Virtualized Geometry*](https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf)（Advances in Real-Time Rendering in Games, SIGGRAPH 2021）
- **UE 官方文档**：[Nanite Virtualized Geometry — Unreal Engine Documentation](https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-virtualized-geometry-in-unreal-engine)
- **UE 源码参考**：`Engine/Source/Developer/NaniteBuilder/Private/`（`NaniteBuilder.cpp`、`ClusterDAG.cpp`、`Cluster.cpp`、`GraphPartitioner.cpp`、`NaniteEncode.cpp`）
- **网格简化论文（QEM）**：Michael Garland, Paul S. Heckbert — [*Surface Simplification Using Quadric Error Metrics*](https://www.cs.cmu.edu/~./garland/Papers/quadrics.pdf)（SIGGRAPH 1997）
- **带属性简化论文**：Hugues Hoppe — [*New Quadric Metric for Simplifying Meshes with Appearance Attributes*](https://hhoppe.com/newqem.pdf)（IEEE Visualization 1999，UE 扩展版 QEM 参考）
- **图划分库（METIS）**：George Karypis, Vipin Kumar — [*METIS: Unstructured Graph Partitioning and Sparse Matrix Ordering System*](https://github.com/KarypisLab/METIS)
- **中文课程**：[GAMES104 第 22 讲 — GPU 驱动的几何管线：Nanite](https://www.bilibili.com/video/BV1Et4y1P7ro)
