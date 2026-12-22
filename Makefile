# Linux host tests need no ROMs or firmware.
HOSTCC ?= cc
OUT ?= out
ARM_CC ?= zig cc -target arm-linux.3.10-musleabihf
ARMFLAGS = -mcpu=cortex_a5+neon+vfp4 -marm -fPIC -O3 -std=gnu11 -ffp-contract=off -fno-sanitize=all -fno-math-errno -Ifrontend -Iinclude $(SDK_FLAGS)
LINK = -shared -pthread -lm -ldl -Wl,-Bsymbolic -Wl,--allow-shlib-undefined
N64 = n64-native
PSX = atm-psx
.PHONY: check n64 psx
check:
	mkdir -p $(OUT)
	$(HOSTCC) -O2 -std=gnu11 $(N64)/check-cpu.c $(N64)/machine.c -lm -o $(OUT)/test-n64
	$(OUT)/test-n64
	$(HOSTCC) -O2 -std=gnu11 -I$(PSX) $(PSX)/tests/sound_check.c $(PSX)/bus.c -lm -o $(OUT)/test-spu
	$(OUT)/test-spu
	$(HOSTCC) -O2 -std=gnu11 $(N64)/probe.c $(N64)/machine.c -lm -o $(OUT)/n64-probe

n64:
	mkdir -p $(OUT)
	$(ARM_CC) $(ARMFLAGS) -DCORE $(NEAD_FLAGS) -DNATIVE_JIT -DARM_ABI=0x547355c $(addprefix $(N64)/,probe.c machine.c render.c core.c) $(LINK) -o $(OUT)/native.so

psx:
	test -f "$(LIBCHDR)/unity.c"
	mkdir -p $(OUT)
	$(ARM_CC) $(ARMFLAGS) -I$(LIBCHDR)/include -fno-strict-aliasing -c $(LIBCHDR)/unity.c -o $(OUT)/chd.o
	$(ARM_CC) $(ARMFLAGS) -fno-strict-aliasing -DARMJIT -DEMIT_WORKER -c $(PSX)/worker_emit.c -o $(OUT)/worker.o
	$(ARM_CC) $(ARMFLAGS) -fno-strict-aliasing -D_GNU_SOURCE -DASYNC_JIT -DARMJIT -c $(PSX)/cpu.c -o $(OUT)/cpu.o
	$(ARM_CC) $(ARMFLAGS) -fno-strict-aliasing -I$(LIBCHDR)/include -DCORE $(addprefix $(PSX)/,bus.c disc.c gte.c core.c gpu.c) $(addprefix $(OUT)/,chd.o worker.o cpu.o) $(LINK) -o $(OUT)/atm-psx.so
