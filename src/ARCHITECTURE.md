# C++ 源码架构

[文档中心](../docs/README.md) · [构建与测试](../docs/development.md)

本文对应代码快照 `c2021d2`。接口签名见 `include/rea_jackcess/`，各格式边界和验证证据见[能力矩阵](../plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)。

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

## 构建与依赖

`src/CMakeLists.txt` 将内部对象包合并为静态库，下游链接 `rea_jackcess::core`。六份空库模板及文本索引权重嵌入库中，其来源与哈希见[第三方资源说明](../third_party/jackcess-5.2.0/README.md)。内部类型位于 `rea_jackcess::detail`。

`adapters/pgeo/` 构建为可选的 `rea_jackcess::pgeo`，通过核心公开 API 提供图层目录映射、属性和原始 SHAPE 读取，以及数据库文件字节克隆。GDAL/ArcGIS 几何互操作仍缺外部验收。CLI 和测试是独立目标，canonical 诊断可使用内部目录结构输出解析上下文。固定 JAR 及第三方对照工具用于验证，核心库的外部链接依赖为 zlib。
