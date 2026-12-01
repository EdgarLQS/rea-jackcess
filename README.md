# rea-jackcess

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**项目已停止主动维护。** Issue、PR 和私密安全报告入口继续保留，回复、合并、安全修复和后续发布均无承诺。需要持续开发时可 fork，构建与验证流程见[贡献指南](CONTRIBUTING.md)。

`rea-jackcess` 是独立的 C++17 原生 MDB/ACCDB 库，以 Jackcess 5.2.0 为兼容基线，采用 Apache-2.0 许可证。核心库依赖 zlib，运行时无需 JVM、libmdb 或 GDAL。

本文对应 `main` 代码快照 `c2021d2`。`0.1.0` 是仓内记录的首期只读版本，`0.2.0-edit-preview` 是普通表编辑里程碑候选。此快照新增的写入能力登记在 [Unreleased](CHANGELOG.md#unreleased)。已登记的 Linux x86_64/ARM64、sanitizer 和 Access 成绩按各自里程碑的范围解读，最新写入快照的外部验收见[能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md#目标平台验收)。

## 快速开始

依赖 CMake 3.16+、支持 C++17 的编译器和 zlib。

```sh
cmake -S . -B build
cmake --build build
(cd build && ctest --output-on-failure)
./build/rea-jackcess --version
```

### 从 C++ 读取

把以下两段分别保存为独立下游工程的 `CMakeLists.txt` 和 `main.cpp`。

```cmake
cmake_minimum_required(VERSION 3.16)
project(read_mdb LANGUAGES CXX)
find_package(rea_jackcess CONFIG REQUIRED)
add_executable(read_mdb main.cpp)
target_link_libraries(read_mdb PRIVATE rea_jackcess::core)
```

```cpp
#include <rea_jackcess/database.hpp>
#include <cstddef>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: read_mdb <database-file>\n";
        return 2;
    }

    const auto db = rea_jackcess::Database::open(argv[1]);
    for (const auto& table : db.tables()) {
        if (!table.is_user_table()) {
            continue;
        }
        auto rows = table.rows();
        std::size_t count = 0;
        while (rows.next()) {
            ++count;
        }
        std::cout << table.name() << '\t' << count << '\n';
    }
}
```

从仓库根目录安装，再把 `<example-dir>` 替换为下游工程目录。安装包也提供 pkg-config 文件，PGeo 下游可链接 `rea_jackcess::pgeo`。

```sh
cmake --install build --prefix "$PWD/build/install"
cmake -S <example-dir> -B build/consumer -DCMAKE_PREFIX_PATH="$PWD/build/install"
cmake --build build/consumer
./build/consumer/read_mdb test_data_only_read/test_mdb.mdb
```

构建选项：`REA_JACKCESS_BUILD_CLI`、`REA_JACKCESS_BUILD_PGEO`、`REA_JACKCESS_INSTALL`（默认 ON）；`REA_JACKCESS_BUILD_FUZZERS` 仅 Clang，默认 OFF，见 [`fuzz/README.md`](fuzz/README.md)。

Windows 仅用于本机开发验证，不在发布平台范围内。MSYS2 UCRT64 下需把 `C:\msys64\ucrt64\bin` 加入 `PATH`（编译器子进程依赖其中的 DLL），并显式指定 `g++.exe`、`gcc.exe` 和 `ninja.exe`。

## CLI

`rea-jackcess` 提供 `--help`、`--version`、`create <file> <v2000|v2003|v2007|v2010|v2016|v2019>`、`inspect <file>`、`canonical <file> [--code-page <n>]`、`export <db> <table> <csv> [--header]` 和 `import <db> <table> <csv> [--header]`。`canonical` 输出已支持 schema、索引定义和行值的 JSON，是与固定 JAR 对照的主要入口。

CLI 读取示例使用仓内样本。导入会修改目标库，应先将目标库复制到工作目录，再对副本运行 `import`。

```sh
./build/rea-jackcess inspect test_data_only_read/test_mdb.mdb
./build/rea-jackcess canonical test_data_only_read/test_mdb.mdb > build/sample.json
```

## 能力概览

| 格式或功能 | 读取 | 写入与限制 |
|---|---|---|
| Jet3（Access 97） | 普通表、索引、保存查询目录，覆盖已验证的 1252/819/28591/936/932/1251 代码页 | 只读 |
| Jet4 V2000/V2003、Generic Jet4 | 普通表、索引、关系、属性和保存查询 | V2000/V2003 建空库。既有库限受支持的表结构、键类型与排序规则，可建表、追加列、建索引、增删改行、保存属性及创建文件链接与关系。Generic Jet4 的修改证据限固定样本的行插入、删除及索引往返 |
| ACE V2007/V2010/V2016/V2019 | 普通表、复杂值、计算列已存结果与扩展日期 | 可建空库并编辑受支持的本地表，向既有多值、附件和版本历史列追加项。复杂列结构变更、复杂值更新和删除未实现 |
| 表达式与保存查询 | 可读查询目录并重建受支持的 SQL 文本 | 默认值、校验和计算列覆盖表达式求值子集，通用 SQL 执行未实现 |
| 编码库 | 调用方通过 `DatabaseOptions::page_codec` 解码 | 编码写入要求 codec 实现 `encode_page`。编码算法由调用方提供 |
| CSV | 导出普通表，复杂列导出外键 | 向支持写入的既有表导入 |
| PGeo | 读取图层、OBJECTID、属性、可用 SRS 和原始 SHAPE 字节 | `Dataset::clone_to` 复制数据库文件，GDAL/ArcGIS 几何互操作尚未验收 |

已知差异还包括真实 AR-10 样本缺失、表和索引删除、列删除与类型变更，以及超出 Usage Map 引用槽容量的超大库。具体支持条件见[能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)和[只读已知差异](plan/Jackcess-C++重写/16-可读特性与已知差异.md)。

## 仓库结构

| 目录 | 职责 |
|---|---|
| `include/rea_jackcess/` | 对外 C++ 接口（`Database`、`Table`、`RowCursor`、`Value`、CSV、PGeo 等） |
| `src/` | 内部实现：`api`、`format`、`page`、`catalog`、`value`、`index`、`io`、`expression`、`write`、`util` |
| `adapters/pgeo/` | 独立 PGeo 适配层 `rea_jackcess::pgeo`，仅依赖核心公开 API |
| `tools/cli/` | `rea-jackcess` 命令行工具 |
| `tools/validation/` | 与固定 Jackcess 5.2.0 的对照脚本和 Java 探针 |
| `tests/` | CTest 单元与格式回归；样本缺失的用例返回 77 或跳过注册 |
| `plan/Jackcess-C++重写/` | 计划、能力矩阵、路线图、已知差异与发布记录 |

## 文档入口

- [源码架构](src/ARCHITECTURE.md)
- [历史计划与验证索引](plan/Jackcess-C++重写/README.md)
- [能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)
- [可读特性与已知差异](plan/Jackcess-C++重写/16-可读特性与已知差异.md)
- [只读发布记录](plan/Jackcess-C++重写/17-只读发布记录.md)
- [普通表可编辑实施计划](plan/Jackcess-C++重写/18-普通表可编辑实施计划.md)
- [普通表可编辑里程碑记录](plan/Jackcess-C++重写/19-普通表可编辑发布记录.md)
- [实施工作包](plan/Jackcess-C++重写/01-实施工作包.md)与[验收门槛](plan/Jackcess-C++重写/02-验收与发布门槛.md)
- [AI 协作指南](AGENTS.md)

## 许可证与参与

本项目以 [Apache License 2.0](LICENSE) 发布，并非 Jackcess 官方项目；上游归属和第三方资源见 [`NOTICE`](NOTICE)。构建约定与 fork 指南见 [`CONTRIBUTING.md`](CONTRIBUTING.md)；安全问题请按 [`SECURITY.md`](SECURITY.md) 私下报告，不要提交公开 issue。
