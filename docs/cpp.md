# 在 C++ 工程中读取用户表

[项目首页](../README.md) · [文档中心](README.md)

先按[快速开始](../README.md#快速开始)构建库。在仓库根目录执行 `mkdir -p build/example`，将以下两个文件保存到该目录。示例默认只读打开数据库，逐行统计每张用户表的记录数。

## CMakeLists.txt

```cmake
cmake_minimum_required(VERSION 3.16)
project(read_mdb LANGUAGES CXX)
find_package(rea_jackcess CONFIG REQUIRED)
add_executable(read_mdb main.cpp)
target_link_libraries(read_mdb PRIVATE rea_jackcess::core)
```

## main.cpp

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

## 安装与运行

在仓库根目录执行。

```sh
cmake --install build --prefix "$PWD/build/install"
cmake -S build/example -B build/consumer -DCMAKE_PREFIX_PATH="$PWD/build/install"
cmake --build build/consumer
./build/consumer/read_mdb test_data_only_read/test_mdb.mdb
```

每行输出表名和行数，以制表符分隔。程序会扫描全部用户表，大库上可能耗时。示例省略了异常处理，应用集成时请捕获 `rea_jackcess::DatabaseError` 并记录可用的错误上下文。

安装包也提供 pkg-config 文件。启用 PGeo 时可链接 `rea_jackcess::pgeo`。详见[构建选项](development.md)和[公开头文件](../include/rea_jackcess/)。
