# make        the CUDA program (needs nvcc from the CUDA toolkit)
# make cpu    the same engine on CPU threads, for testing; slower than viewer/life-multicore
# The default covers RTX 20xx and later. For older cards: make ARCH=60 (needs CUDA 12 or older)
ARCH ?= 75
NVCC ?= nvcc
clife_gpu: clife_gpu.cpp engine.h
	$(NVCC) -x cu -std=c++17 -O3 -gencode arch=compute_$(ARCH),code=[compute_$(ARCH),sm_$(ARCH)] clife_gpu.cpp -o $@
cpu: clife_gpu.cpp engine.h
	g++ -std=c++20 -O3 -march=native -pthread -DNT=1 clife_gpu.cpp -o clife_cpu
clean:
	rm -f clife_gpu clife_cpu
.PHONY: cpu clean
