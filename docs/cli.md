# 命令行指南

[项目首页](../README.md) · [文档中心](README.md) · [格式支持](compatibility.md)

完成[快速开始](../README.md#快速开始)后，从仓库根目录运行以下命令。用 `./build/rea-jackcess --help` 查看参数，`--version` 查看构建版本。

## 检查数据库与导出 JSON

```sh
./build/rea-jackcess inspect test_data_only_read/test_mdb.mdb
./build/rea-jackcess canonical test_data_only_read/test_mdb.mdb > build/sample.json
```

样本的 `inspect` 输出包含 `"format":"Jet4"` 和 `"pageSize":4096`。要核对表结构、索引定义和行值，请检查 `sample.json` 的 `tables` 和 `errors` 字段。该 JSON 用于与固定 Jackcess JAR 对照，可能包含实际数据，分享前请检查内容。

需要显式指定代码页时使用 `canonical <file> --code-page <n>`。根据源库编码选择数字，Jet3 已验证范围见[格式支持](compatibility.md)。

## 导出 CSV

```sh
./build/rea-jackcess export test_data_only_read/test_mdb.mdb '二维线' build/lines.csv --header
```

`--header` 在第一行写入列名。复杂列导出的是外键，CSV 无法完整备份附件、索引或关系。

## 向已有表追加 CSV

准备自己的可写数据库和新增记录。以下示例假设 `source.accdb` 中已有本地表 `Customers`，且 `new-customers.csv` 首行含列名。只在副本上操作。

```sh
cp source.accdb build/customers-copy.accdb &&
  ./build/rea-jackcess import build/customers-copy.accdb Customers new-customers.csv --header
```

带 `--header` 时按列名映射，未知列名会报错。省略时按表列顺序读取，每行字段数必须与表列数相同。[导入实现](../src/io/csv.cpp)分批追加记录。若中途失败，前面的批次可能已写入。修正输入后请从原件重新复制，避免重复追加。

## 创建空库

```sh
./build/rea-jackcess create build/empty.accdb v2010
```

使用新路径。Jet4 可选 `v2000`、`v2003`，ACE 可选 `v2007`、`v2010`、`v2016`、`v2019`。空库中没有可供导入的用户表，请先通过 [C++ API](../include/rea_jackcess/database.hpp) 建表。
