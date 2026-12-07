# pim-move-sim

**pim-move-sim** extends Ramulator to simulate CPU-mediated data movement between conventional DRAM and PIM memory at the cycle level. It models separate DRAM and PIM memory systems and replays copy traces assigned to individual CPU cores. Each destination WRITE is issued only after all source READs it depends on have completed.

The simulator includes a CPU instruction window, a shared last-level cache, and separate DRAM/PIM memory controllers. It runs without PIM hardware or the UPMEM SDK.

## Build and run

Build on 64-bit Linux with a C++17 compiler (GCC or Clang) and CMake 3.16 or newer. The test suite uses Python 3.8 or newer. Set `-DBUILD_TESTING=OFF` when configuring a simulator-only build.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
(cd build && ctest --output-on-failure)

./build/pim-move-sim configs/d2p.cfg
./build/pim-move-sim configs/p2d.cfg
```

Each example replays a supplied trace set for a **1 MiB transfer across 512 modeled DPUs**. The trace files are in `traces/D2P/1MB/` and `traces/P2D/1MB/`. Each direction assigns 32 trace files across eight simulated cores.

The simulator writes cycle counts and request counters to `results/d2p.json` and `results/p2d.json`, with detailed `.stats` files alongside them. Paths resolve relative to each configuration file. The example clock ratio (`8:3:3`) represents a 3.2 GHz CPU clock and a 1.2 GHz memory clock (DDR4-2400).

## Configuration

| Setting | Location |
| --- | --- |
| Simulated core count, clock ratios, switching, trace directory | `configs/d2p.cfg`, `configs/p2d.cfg` |
| Which traces each simulated CPU core replays | `traces/{D2P,P2D}/1MB/core0_trace.cfg` through `core7_trace.cfg` |
| CPU IPC and instruction-window size | `src/CPUConfig.h` |
| DRAM/PIM timing and organization | `configs_mem/` |
| Address mapping | `mappings/` |

Each `coreN_trace.cfg` entry pairs a trace filename with its transfer direction.

## Optional hardware benchmark

The code in `benchmarks/cpu-dpu/` is adapted from the PrIM CPU–DPU microbenchmark by the SAFARI Research Group at ETH Zürich. [Upstream `CMU-SAFARI/prim-benchmarks` repository](https://github.com/CMU-SAFARI/prim-benchmarks) · [Original `Microbenchmarks/CPU-DPU` source](https://github.com/CMU-SAFARI/prim-benchmarks/tree/main/Microbenchmarks/CPU-DPU)

This adaptation times `dpu_prepare_xfer` and synchronous `dpu_push_xfer` on 512 physical UPMEM DPUs. The host flushes the relevant buffer before starting each transfer timer. With the UPMEM SDK active, build the benchmark with `make -C benchmarks/cpu-dpu`.

The benchmark includes the upstream copyright notice, © 2021 SAFARI Research Group at ETH Zürich, and its MIT license. [Benchmark license](benchmarks/cpu-dpu/LICENSE)

## Validation

`ctest` runs 19 scenarios covering dependency ordering, memory routing, shared-cache behavior, switching, queue pressure, invalid traces, and both complete 1 MiB examples. A sanitizer build runs the 17 smaller scenarios:

```sh
cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Debug -DPIMSYS_SANITIZERS=ON
cmake --build build-sanitize -j 4
(cd build-sanitize && ctest --output-on-failure)
```

## Ramulator attribution

pim-move-sim builds on the memory-system and controller code from Ramulator, developed by the SAFARI Research Group at Carnegie Mellon University. The original copyright notice and MIT license are included in this repository. [Ramulator source](https://github.com/CMU-SAFARI/ramulator) · [MIT license](LICENSE)

Yoongu Kim, Weikun Yang, and Onur Mutlu. [*Ramulator: A Fast and Extensible DRAM Simulator*](https://doi.org/10.1109/LCA.2015.2414456). IEEE Computer Architecture Letters, 2016.

## Acknowledgement

This research is funded by the generous support from the following organization:

- Institute of Information & Communications Technology Planning & Evaluation(IITP) grant funded by the Korea government(MSIT) (No.RS-2024-00438851, (SW Starlab) High-performance Privacy-preserving Machine Learning System and System Software) and (No. RS-2024-00457882, National AI Research Lab Project)
