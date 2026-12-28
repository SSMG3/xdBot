# Standalone repair tests

The engine tests need a C++23 compiler and no Geode SDK. From the repository root:

```powershell
g++ -std=c++23 -O2 -Wall -Wextra -Wpedantic tests/macro_repair_engine_test.cpp -o tests/macro_repair_engine_test.exe
./tests/macro_repair_engine_test.exe
```

With Node.js, extract a legacy MessagePack GDR into a text file and check its input cleanup.

```powershell
node tests/extract_gdr_inputs.mjs "D:/Downloads3/Raw Concrete.gdr" tests/inputs.tmp
./tests/macro_repair_engine_test.exe --fixture tests/inputs.tmp
```

The fixture check covers input validation, cleanup and, for macros recorded in practice mode, whether the search can undo timing offsets added after some of the checkpoints. The simulated tests cover timing search and trial decisions. Neither runs Geometry Dash or verifies level physics. Remove the generated executable and input file after testing.

To check the supplied macro and level together, run

```powershell
node tests/inspect_repair_fixture.mjs "D:/Downloads3/Raw Concrete.gdr" "D:/Downloads3/Raw Concrete.gdlvl"
```

This checks the level name, compressed file structure, object positions and macro metadata. It cannot establish the exact level revision or simulate gameplay physics.
