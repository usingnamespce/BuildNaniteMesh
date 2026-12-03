模型文件来源：https://graphics.stanford.edu/data/3Dscanrep/

PLY 转 OBJ
==========

ply_to_obj.py 每次只转换一个指定的 PLY 文件
需要 Python 3.8 或更高版本，无需安装第三方库。

运行：

  python .\ply_to_obj.py .\dragon_recon\dragon_vrip_res4.ply

默认在输入文件旁生成同名的 OBJ（此例为 dragon_recon\dragon_vrip_res4.obj）。
可以用 -o 或 --output 指定输出文件；路径包含空格时请加引号：

  python .\ply_to_obj.py "D:\Models\my model.ply" -o "D:\Output\my model.obj"

为保护已有文件，默认不覆盖同名 OBJ。确认需要覆盖时使用：

  python .\ply_to_obj.py .\dragon_recon\dragon_vrip_res4.ply --overwrite

查看命令行帮助：

  python .\ply_to_obj.py --help

脚本支持 ASCII 和二进制 PLY，保留顶点坐标并输出三角面。
有 range_grid 的扫描数据会按采样网格生成三角面，不应用 .conf 中的配准位姿。
没有面也没有采样网格的点云只输出顶点，不生成表面。不会导出法线、颜色、纹理或材质。
