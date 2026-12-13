# 从建库到导出 CSV

这是独立的下游工程，只使用安装后的公开头文件和 `rea_jackcess::core`。先完成[默认构建](../README.md#快速开始)，随后从仓库根目录运行以下命令。

```sh
cmake --install build --prefix "$PWD/build/install"
cmake -S examples -B build/examples -DCMAKE_PREFIX_PATH="$PWD/build/install"
cmake --build build/examples
cd build/examples
dir=$(mktemp -d ./run.XXXXXX)
./create_database "$dir/people.mdb"
cp "$dir/people.mdb" "$dir/work.mdb"
./edit_table "$dir/work.mdb"
./read_database "$dir/work.mdb"
./export_csv "$dir/work.mdb" People > "$dir/people.csv"
cat "$dir/people.csv"
```

1. [建库](create_database/main.cpp)创建 Jet4 V2003 文件和带唯一索引的 People 表。目标文件已存在时退出。
2. [编辑](edit_table/main.cpp)在副本上插入 Id 为 1 的记录，再按返回的 RowId 更新姓名。重复运行请使用新副本。
3. [读取](read_database/main.cpp)逐表扫描，应看到 People 表有一条记录。
4. [导出](export_csv/main.cpp)把指定表写到标准输出。CSV 应包含标题 `Id,Name` 和数据 `1,Ada Lovelace`。

[返回文档中心](../docs/README.md)
