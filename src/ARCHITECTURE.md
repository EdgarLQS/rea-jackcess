# C++ 源码架构

[文档中心](../docs/README.md) · [构建与测试](../docs/development.md)

本文按当前目录描述实现。接口签名见[公开头文件](../include/rea_jackcess/)，各格式边界和历史验证证据见[能力矩阵](../plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)。

## 公开接口

| 职责 | 接口与行为 |
|---|---|
| 数据库 | `Database::open` 默认只读，受支持的格式可显式读写打开。读写句柄持有 advisory 写锁。`Database::create` 以固定模板创建 Jet4 V2000/V2003 或 ACE V2007/V2010/V2016/V2019 空库 |
| 表和行 | `Table`、`Row`、`RowId`、`RowCursor` 提供 schema、投影、行访问及受支持的索引扫描和查找。写入包含建表、追加列、建索引和普通行增删改 |
| 值和复杂列 | `Value` 与类型化载荷描述基础值和长值。ACE 复杂列提供原始关联行和类型化读取，并支持向既有多值、附件和版本历史列追加项 |
| 元数据 | 提供关系、属性、链接表和保存查询目录。受支持的关系可创建并执行参照检查及级联，属性块可保存，文件链接可登记。保存查询支持重建对应 SQL 文本 |
| 扩展与工具 | `PageCodec` 由调用方提供页解码和可选编码。CSV 提供普通表导出及导入。`DatabaseError` 提供可获得的文件、页、表、行、列上下文 |

## 内部包

| 包 | 职责 |
|---|---|
| `src/api/` | 公开门面、数据库状态及元数据操作的编排，包括关系、链接表、保存查询和复杂列 |
| `src/format/` | Jet/ACE 版本、磁盘布局、头部掩码和编码键识别 |
| `src/page/` | 有界页 I/O、行目录、缓存、写锁与写前日志。可对非零页使用 codec，页 0 原样处理。写日志保留改动前的原始磁盘字节 |
| `src/catalog/` | 系统目录、表定义、属性块、Usage Map、行读取及物理元数据 |
| `src/value/` | 值与长值编解码，包括 NUMERIC、扩展日期和 ACE 附件 OLE wrapper。deflate 解码使用 zlib |
| `src/index/` | B-tree 读取、键定位和范围扫描，及固定文本排序规则的键编码 |
| `src/expression/` | 默认值、校验规则和计算列使用的表达式求值子集。完整 Jackcess 函数与区域行为待对齐，通用 SQL 执行未实现 |
| `src/io/` | CSV 导入导出，通过公开的表与值接口访问数据 |
| `src/write/` | 建库、表定义与系统目录写出、行写入、长值分配及回收、索引分裂与合并、关系校验及级联。页修改经写入上下文和日志协调 |
| `src/util/` | SHA-256、代码页与共享小端读写辅助函数 |

## 从公开接口定位实现

| 开发任务 | 入口 | 继续追踪 |
|---|---|---|
| 打开数据库、构造表句柄 | [database.cpp](api/database.cpp) | [共享状态和元数据转换](api/database_state.cpp) · [句柄内部结构](api/database_internal.hpp) |
| 建库、建表、创建关系 | [database_create.cpp](api/database_create.cpp) | [建库](write/jet4_database_creator.cpp) · [建表](write/jet4_table_creator.cpp) · [关系](write/jet4_relationship_creator.cpp) |
| 修改表定义、读写行 | [表操作](api/table_access.cpp) | [构建器](api/table.cpp) · [属性](api/properties.cpp) · [写入接口](write/jet4_row_writer.hpp) |
| 改投影、匹配或索引查找 | [游标](api/row_cursor.cpp) | [行对象](api/row.cpp) · [索引扫描](index/index_cursor.cpp) · [行读取](catalog/row_reader.cpp) |
| 处理外部链接与复杂列 | [链接表](api/linked_table.cpp) | [复杂值读取](api/complex_values.cpp) · [复杂值追加](write/complex/complex_writer.cpp) |

### 写入路径

以一次普通表更新为例，`Table::update_row` 构造 `Jet4WriteContext`，在 [run_jet4_write_operation](write/transaction/write_operation.cpp) 中调用 [update_jet4_row](write/jet4_row_writer.cpp)。[行更新](write/row/update.cpp)保留级联所需的旧值。父行写入后，入口根据旧值执行[外键级联](write/constraint/foreign_keys.cpp)。

| 修改内容 | 相关实现 |
|---|---|
| 追加、更新、删除 | [append.cpp](write/row/append.cpp) · [update.cpp](write/row/update.cpp) · [remove.cpp](write/row/remove.cpp) |
| 布局、默认值、校验、字段编码 | [表布局](write/row/table_layout.cpp) · [约束](write/constraint/validation.cpp) · [编码器](write/row/row_encoder.cpp) |
| 溢出行与长值空间 | [数据页与 Usage Map](write/row/data_pages.cpp) · [长值分配和回收](write/row/long_values.cpp) |
| 维护已有索引 | [键编码](write/index/encode_key.hpp) · [键与计数变更](write/index/index_updater.cpp) · [索引页操作](write/jet4_index_entry.cpp) |
| 追加列、创建索引 | [表定义变更](write/schema/schema_writer.cpp) |
| 落盘与恢复 | [页写入和刷新](write/transaction/write_pages.hpp) · [页日志](page/write_journal.cpp) |

`transaction/` 负责内部写操作的撤销和刷新。外层操作共享 `PageWriteUndo`，失败时尝试恢复文件与缓存行数。没有外层上下文时，页写入使用局部撤销记录。这里没有对调用者开放跨多次 API 调用的事务，CSV 分批导入仍可能保留已完成的批次。

### 新增功能的验证路径

例如修改索引键编码时，先对照[格式支持](../docs/compatibility.md)确认适用范围，在[测试套件](../tests/suites/)增加对应读写用例。运行 `ctest --preset dev -L '^index$'` 快速检查，随后跑完整测试，检查外部语料缺失造成的跳过项。改动公开接口或安装逻辑时，再编译[独立下游示例](../examples/README.md)。

## 构建与依赖

`src/CMakeLists.txt` 将内部对象包合并为动态库，下游链接 `rea_jackcess::core`。六份空库模板及文本索引权重嵌入库中，其来源与哈希见[第三方资源说明](../third_party/jackcess-5.2.0/README.md)。内部类型位于 `rea_jackcess::detail`。

`adapters/pgeo/` 默认编入同一动态库并保留兼容目标 `rea_jackcess::pgeo`，通过核心公开 API 提供图层目录映射、属性和原始 SHAPE 读取，以及数据库文件字节克隆。GDAL/ArcGIS 几何互操作仍缺外部验收。CLI 和测试是独立目标，canonical 诊断可使用内部目录结构输出解析上下文。固定 JAR 及第三方对照工具用于验证，核心库的外部链接依赖为 zlib。

- [预设](../CMakePresets.json)定义常用构建组合。关闭 CLI 或 PGeo 时，仅注册仍可运行的测试。
- [模板嵌入](../cmake/EmbedTemplates.cmake)核对每份空库的 SHA-256，再通过[源文件模板](../cmake/database_templates.cpp.in)生成版本分派和字节数组。
- [安装规则](../cmake/Install.cmake)导出动态库、可选目标、头文件和包配置。安装后可用[独立消费工程](../tools/validation/package-consumer/)验证核心与 PGeo 链接。
