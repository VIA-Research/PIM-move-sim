CC ?= cc
NR_DPUS := 512
NR_TASKLETS := 1
BL := 10
COMMON_FLAGS := -Wall -Wextra -I support -DNR_DPUS=$(NR_DPUS) -DNR_TASKLETS=$(NR_TASKLETS) -DBL=$(BL) -DPUSH
HEADERS := support/common.h support/params.h

.PHONY: all clean
all: bin/host_code bin/dpu_code

bin:
	mkdir -p $@

bin/host_code: host/measure.c $(HEADERS) Makefile | bin
	$(CC) $(COMMON_FLAGS) -std=c11 -O3 $< -o $@ $$(dpu-pkg-config --cflags --libs dpu)

bin/dpu_code: dpu/task.c support/common.h Makefile | bin
	dpu-upmem-dpurte-clang $(COMMON_FLAGS) -O2 $< -o $@

clean:
	$(RM) bin/host_code bin/dpu_code
