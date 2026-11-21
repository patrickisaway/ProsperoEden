# Before: shader sweep failures

Generated from the full replay described in [the sweep report](shader-sweep-20261104.md).
Successful compilations are omitted. Context failures are incomplete captures, not compiler defects.

| Game | Stage | Phase | Opcode | Cause | Count |
|---|---|---|---|---|---:|
| T-4C3F0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 809 |
| T-4C3F0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 352 |
| T-474A0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 253 |
| T-474A0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 251 |
| T-47C60 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 125 |
| T-474A0 | vertex | process |  | compiler exited -6:  | 124 |
| T-47EF0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 120 |
| T-4D420 | geometry | validate |  | error: line 83: Operand 3 of Decorate requires one of these capabilities: Tessellation    OpDecorate %gl_TessCoord BuiltIn TessCoord | 108 |
| T-47EF0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 98 |
| T-4C3F0 | compute | context |  | Uncaptured storage pointer classification at 0x... | 89 |
| T-47C60 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 83 |
| T-48E00 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 66 |
| T-48E00 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 59 |
| T-474A0 | compute | context |  | Uncaptured storage pointer classification at 0x... | 27 |
| T-47EF0 | compute | context |  | Uncaptured storage pointer classification at 0x... | 25 |
| T-4E880 | compute | context |  | Uncaptured storage pointer classification at 0x... | 17 |
| T-47C60 | compute | context |  | Uncaptured storage pointer classification at 0x... | 17 |
| T-48E00 | compute | context |  | Uncaptured storage pointer classification at 0x... | 15 |
| T-47720 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 5 |
| 040057c02159a000 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 4 |
| T-47720 | compute | context |  | Uncaptured storage pointer classification at 0x... | 4 |
| T-47720 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 4 |
| 040057c02159a000 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 2 |
| T-48E00 | vertex | process |  | compiler exited -6:  | 2 |
| T-474A0 | geometry | context |  | Uncaptured storage pointer classification at 0x... | 2 |
| T-474A0 | geometry | process |  | compiler exited -6:  | 2 |
| T-4D420 | tess-control | lower | 0x923 | native stage buffer access mode | 2 |
| T-4D420 | tess-eval | lower | 0x321 | native indexed/patch attribute access | 1 |
| T-4D420 | vertex | context |  | Graphics compilation requires a native header or captured environment | 1 |
| T-47C60 | compute | context |  | Uncaptured texture pixel format at 0x... | 1 |
