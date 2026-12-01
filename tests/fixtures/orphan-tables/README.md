# Object-name grammar fixtures

These fixtures are generated with the fixed Jackcess 5.2.0 JAR and committed so `name_grammar` runs
without a JVM. The ACE fixture uses `dao-odd-names.accdb` as the source for its table shape.

| File | Format | Bytes | SHA-256 |
|---|---|---:|---|
| `name-grammar-v2000.mdb` | Jet4 V2000 | 192,512 | `19129e0e524326f77391d7483bba01ff1972a594560c4ccc631ed2146b74ebba` |
| `name-grammar-v2003.mdb` | Jet4 V2003 | 303,104 | `49e46cc3ce3123f31b21e985046f121ba57b14bca2592c66eed81501028b5b6e` |
| `name-grammar-v2016.accdb` | ACE V2016 | 446,464 | `a4dd7bff0ec4a8697cc9a881dc0068545df2e0e1464ece488831a56f4e69d23c` |

## Jet4 fixtures

- `Plain` has `Id=1`, text `t`, and a primary key.
- `xµ` (U+00B5) and `xμ` (U+03BC) are separate Type=1 catalog entries with one-column definitions and rows `3` and `4`. The fixed JAR lists only `xµ` because its case-insensitive name set keeps the first match from catalog-index traversal. Both C++ table objects remain readable, while `xμ` has `is_listed() == false`.
- `Drop` has `Id=5` and no table index.
- `Hidden` is the renamed `F_FFFE` entry, has `Id=2`, no table index, and carries the hidden flag `0x08`.

`JackcessNameGrammarFixture.java` collects a `Row` snapshot of `MSysObjects` before deleting or
replacing catalog rows. Mutating rows during the JAR's index-cursor iteration can invalidate that
cursor and damage the generated database.

## ACE fixture

`name-grammar-v2016.accdb` contains one-row tables `xµ`, `x豈` (U+8C48), `x豉` (U+8C49), and `xµa`.
Their rows have IDs `2` through `5`.

## Regeneration

The pinned JAR is `/private/tmp/rea-ci-jars/jackcess-5.2.0.jar`, SHA-256
`9451d6f336cfaa82f5af178d5f6668b933cda4f27e261f29a1faa83630f95775`. It requires
`commons-lang3-3.14.0.jar` and `commons-logging-1.2.jar` from the same directory.

```sh
JACKCESS_JAR=/private/tmp/rea-ci-jars/jackcess-5.2.0.jar
COMMONS_LANG=/private/tmp/rea-ci-jars/commons-lang3-3.14.0.jar
COMMONS_LOGGING=/private/tmp/rea-ci-jars/commons-logging-1.2.jar
JACKCESS_CP="$JACKCESS_JAR:$COMMONS_LANG:$COMMONS_LOGGING"
fixture_dir=/private/tmp/rea-name-grammar-classes
mkdir -p "$fixture_dir"
javac -cp "$JACKCESS_CP" -d "$fixture_dir" \
    tools/validation/JackcessNameGrammarFixture.java tools/validation/JackcessAceNameGrammarFixture.java
java -cp "$fixture_dir:$JACKCESS_CP" JackcessNameGrammarFixture \
    tests/fixtures/orphan-tables/name-grammar-v2000.mdb V2000
java -cp "$fixture_dir:$JACKCESS_CP" JackcessNameGrammarFixture \
    tests/fixtures/orphan-tables/name-grammar-v2003.mdb V2003
java -cp "$fixture_dir:$JACKCESS_CP" JackcessAceNameGrammarFixture \
    test_data_only_read/upstream-jackcess-dotnet/dao-odd-names.accdb \
    tests/fixtures/orphan-tables/name-grammar-v2016.accdb 'x\u00b5' 'x\u8c48' 'x\u8c49' 'x\u00b5a'
```

Check the generated hashes above and run `(cd build && ctest -R name_grammar --output-on-failure)`.

## State (2026-11-30)

`name_grammar` passes. Its direct `read_table_schema_catalog()` check confirms that `xµ` is listed
and the readable `xμ` alias is not. The test also checks the public `Table::is_listed()` result.
