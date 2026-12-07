#ifndef PIMSYS_CPU_CONFIG_H
#define PIMSYS_CPU_CONFIG_H

namespace ramulator {
// Original Cascade Lake approximation, independent of any accelerator.
struct CPUConfig {
    static int max_ipc() { return 4; }
    static int instruction_window() { return 224; }
};
}
#endif
