# Object-name grammar fixtures

`name-grammar-v2000.mdb`, `name-grammar-v2003.mdb` and `name-grammar-v2016.accdb` are written by the
fixed Jackcess 5.2.0 JAR and committed so the object-name regression (`name_grammar`) runs without a
JVM. They are not derived from Access or from the fixed JAR's own test data.

| File | Format | Bytes | SHA-256 |
|---|---|---|---|
| `name-grammar-v2000.mdb` | Jet4 V2000 | 172,032 | `1ccdea4ae2da5064c3b207d6bef0464250d83370c670f4ec5bb0e825237b552d` |
| `name-grammar-v2003.mdb` | Jet4 V2003 | 286,720 | `fdf96115ead00cd0879a6952f6070175d736cfa2f2fea05287960e291a9cfff1` |
| `name-grammar-v2016.accdb` | ACE V2016 | 446,464 | `665a76ebe4ebe934b2c6cfac8abdb0509b94e7de298c13100d3cbc7afd6971f5` |

## Jet4 fixtures

Tables, each with one row (`Id`/`Text`, `Plain` and `x\u00b5` carry a primary key):

- `Plain`: ordinary table (row `1`, `t`);
- `Drop`: ordinary table with no index (row `5`);
- `x\u00b5` (U+00B5): two rows (`3`, `4`), the only listed row of its case-folded name;
- alias `x\u03bc` (U+03BC): the fixed JAR refuses to create it because it equals `x\u00b5` after
  case folding; its catalog entry is written by renaming a free `F_FDD0` entry, so both names share
  one definition page;
- `Hidden`: the demoted `F_FDD0` entry (`Type = 1`, flags `0x08`), renamed in place by the
  generator after its definition page was created without an index. The JAR lists it and returns a
  table for it, but its row directory still only describes `Id` and updating it fails on the missing
  index; this library reads the row through its stored `Id` only.

## ACE fixture

`name-grammar-v2016.accdb` holds four one-column tables `x\u00b5`, `x\u8c48`, `x\u8c49`, `x\u00b5a`
with rows `2`..`5`. The names differ only in a case-folding or compatibility class, in the way
non-ASCII names pasted into Access can.

## Regeneration

```sh
javac -cp "$JACKCESS_JAR" -d "$fixture_dir" \
    tools/validation/JackcessNameGrammarFixture.java tools/validation/JackcessAceNameGrammarFixture.java
java -cp "$fixture_dir:$JACKCESS_JAR" JackcessNameGrammarFixture tests/fixtures/orphan-tables/name-grammar-v2000.mdb V2000
java -cp "$fixture_dir:$JACKCESS_JAR" JackcessNameGrammarFixture tests/fixtures/orphan-tables/name-grammar-v2003.mdb V2003
java -cp "$fixture_dir:$JACKCESS_JAR" JackcessAceNameGrammarFixture \
    test_data_only_read/upstream-jackcess-dotnet/dao-odd-names.accdb \
    tests/fixtures/orphan-tables/name-grammar-v2016.accdb 'x\u00b5' 'x\u8c48' 'x\u8c49' 'x\u00b5a'
```

## Known state (2026-11-30)

`name_grammar` currently **fails**: the new `Table::is_listed()` probe does not detect that the
catalog index lists only the first row of `x\u00b5`/`x\u03bc`, so this library lists `x\u03bc` where
the catalog grammar says it should not. The fixture fixes the inputs; the probe needs fixing before
the test can assert the listed set. See `name_grammar_test.cpp` for the intended assertions.
