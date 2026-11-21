# Before: static library shader diagnostics

Counts are code/control allocations, not distinct bytecode or runtime draws.
Context gaps are not compiler successes or demonstrated compiler bugs.
See [the coverage report](shader-sweep-all-games-20261104.md).

| Game | Stage | Phase | Opcode | Cause | Count |
|---|---|---|---|---|---:|
| T-48E00 | fragment | context |  | Uncaptured constant buffer value at 0x... | 3255 |
| T-474A0 | fragment | context |  | Uncaptured constant buffer value at 0x... | 2674 |
| T-43800 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 2387 |
| T-474A0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 2264 |
| T-4C3F0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 2036 |
| T-474A0 | fragment | lower | 0x947 | native branch convergence mode | 1608 |
| T-47EF0 | fragment | context |  | Uncaptured constant buffer value at 0x... | 1535 |
| T-4D1D0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 537 |
| T-4D1D0 | fragment | context |  | Uncaptured constant buffer value at 0x... | 431 |
| T-43800 | vertex | context |  | Uncaptured constant buffer value at 0x... | 401 |
| T-4C3F0 | vertex | context |  | Uncaptured constant buffer value at 0x... | 357 |
| T-4C3F0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 338 |
| T-48E00 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 330 |
| T-4D1D0 | compute | context |  | compute launch and resource context not established | 313 |
| T-441E0 | fragment | context |  | Uncaptured constant buffer value at 0x... | 301 |
| T-48E00 | vertex | context |  | Uncaptured constant buffer value at 0x... | 198 |
| T-43800 | fragment | context |  | Uncaptured constant buffer value at 0x... | 167 |
| T-474A0 | vertex | context |  | Uncaptured constant buffer value at 0x... | 143 |
| T-47EF0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 127 |
| T-4C3F0 | fragment | context |  | Uncaptured constant buffer value at 0x... | 109 |
| T-4D1D0 | compute | lower | 0x99c | unsupported native opcode | 106 |
| T-4D1D0 | mesh | context |  | unverified mesh bytecode envelope and launch metadata | 88 |
| T-47EF0 | vertex | context |  | Uncaptured constant buffer value at 0x... | 78 |
| T-4D1D0 | compute | lower | 0x998 | unsupported native opcode | 72 |
| T-4D1D0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 72 |
| T-48E00 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 70 |
| T-441E0 | compute | context |  | compute launch and resource context not established | 66 |
| T-4D1D0 | tess-eval | context |  | Uncaptured storage pointer classification at 0x... | 57 |
| T-47EF0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 52 |
| T-4A480 | vertex | context |  | Uncaptured constant buffer value at 0x... | 50 |
| T-4D1D0 | compute | lower | 0x499 | unsupported native opcode | 47 |
| T-43800 | fragment | context |  | Native allocation lacks a complete runtime capture | 44 |
| T-441E0 | vertex | context |  | Uncaptured constant buffer value at 0x... | 36 |
| T-48E00 | vertex | lower | 0x4a4 | unsupported native opcode | 36 |
| T-4D1D0 | compute | lower | 0x98e | native global reduction mode | 36 |
| T-474A0 | fragment | context |  | Native allocation lacks a complete runtime capture | 33 |
| T-43800 | fragment | lower | 0x624 | native multiply wide addend mode | 24 |
| T-4D1D0 | tess-control | context |  | Uncaptured storage pointer classification at 0x... | 24 |
| T-441E0 | fragment | context |  | Native allocation lacks a complete runtime capture | 20 |
| T-47EF0 | compute | context |  | compute launch and resource context not established | 16 |
| T-4D1D0 | geometry | lower | 0xb66 | native instruction before exit setup state is dead | 16 |
| T-43800 | vertex | context |  | Native allocation lacks a complete runtime capture | 15 |
| T-4A480 | fragment | lower | 0x89a | unsupported native opcode | 12 |
| T-4D1D0 | geometry | lower | 0x321 | native instruction before exit setup state is dead | 11 |
| T-47EF0 | fragment | context |  | Native allocation lacks a complete runtime capture | 10 |
| T-47EF0 | geometry | lower | 0x321 | native instruction before exit setup state is dead | 10 |
| T-48E00 | fragment | lower | 0x326 | native register shadowing mode | 10 |
| T-43800 | vertex | lower | 0x88c | native uniform comparison mode | 10 |
| T-4D1D0 | geometry | lower | 0x890 | native instruction before exit setup state is dead | 9 |
| T-474A0 | geometry | context |  | Uncaptured storage pointer classification at 0x... | 6 |
| T-43800 | geometry | lower | 0x947 | native instruction before exit setup state is dead | 6 |
| T-4D1D0 | task | context |  | unverified task bytecode envelope and launch metadata | 6 |
| T-4A480 | fragment | context |  | Uncaptured constant buffer value at 0x... | 5 |
| T-47EF0 | compute | context |  | Native allocation lacks a complete runtime capture | 5 |
| T-441E0 | compute | lower | 0x981 | native global load uniform addressing mode | 4 |
| T-441E0 | fragment | context |  | Uncaptured storage pointer classification at 0x... | 4 |
| T-48E00 | fragment | lower | 0x202 | native register shadowing mode | 4 |
| T-48E00 | fragment | lower | 0x4a4 | unsupported native opcode | 4 |
| T-4D1D0 | fragment | lower | 0x624 | native multiply wide addend mode | 4 |
| T-4D1D0 | fragment | lower | 0xf63 | native texture gather mode | 4 |
| T-441E0 | compute | context |  | Native allocation lacks a complete runtime capture | 3 |
| T-47EF0 | compute | context |  | Uncaptured storage pointer classification at 0x... | 3 |
| T-43800 | vertex | lower | 0x28c | native uniform comparison mode | 3 |
| T-4D1D0 | fragment | lower | 0xb66 | native texel fetch mode or descriptor binding | 3 |
| T-441E0 | vertex | context |  | Native allocation lacks a complete runtime capture | 2 |
| T-4C3F0 | vertex | context |  | Native allocation lacks a complete runtime capture | 2 |
| T-4C3F0 | vertex | lower | 0x634 | unsupported native opcode | 2 |
| T-48E00 | fragment | lower | 0x220 | native program uses lowering scratch registers | 2 |
| T-48E00 | fragment | lower | 0x220 | native register shadowing mode | 2 |
| T-48E00 | fragment | lower | 0x423 | native register shadowing mode | 2 |
| T-43800 | geometry | lower | 0x81c | native instruction before exit setup state is dead | 2 |
| T-43800 | geometry | lower | 0x94d | native instruction before exit setup state is dead | 2 |
| T-4D1D0 | compute | lower | 0x364 | unsupported native opcode | 2 |
| T-4D1D0 | fragment | context |  | Native allocation lacks a complete runtime capture | 2 |
| T-4D1D0 | fragment | lower | 0x817 | native integer min/max mode | 2 |
| T-4D1D0 | fragment | lower | 0x890 | native integer carry mode | 2 |
| T-4D1D0 | fragment | lower | 0x947 | native branch convergence mode | 2 |
| T-4D1D0 | fragment | lower | 0xc08 | unsupported native opcode | 2 |
| T-4D1D0 | geometry | lower | 0x20b | native instruction before exit setup state is dead | 2 |
| T-441E0 | compute | lower | 0x386 | native global store register addressing mode | 1 |
| T-441E0 | compute | lower | 0x38d | unsupported native opcode | 1 |
| T-441E0 | compute | lower | 0x3c4 | native warp sum mode | 1 |
| T-441E0 | compute | lower | 0x986 | native global store uniform addressing mode | 1 |
| T-441E0 | fragment | lower | 0x947 | native branch convergence mode | 1 |
| T-441E0 | vertex | context |  | Uncaptured storage pointer classification at 0x... | 1 |
| T-47EF0 | compute | lower | 0x38d | unsupported native opcode | 1 |
| T-47EF0 | compute | lower | 0x98e | native global reduction mode | 1 |
| T-4D1D0 | fragment | lower | 0x499 | unsupported native opcode | 1 |
| T-4D1D0 | fragment | lower | 0xb6f | native texture descriptor buffer conflict | 1 |
| T-4D1D0 | geometry | context |  | Uncaptured storage pointer classification at 0x... | 1 |
| T-4D1D0 | vertex | context |  | Uncaptured constant buffer value at 0x... | 1 |
