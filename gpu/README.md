# The tile HashLife on a GPU (experiment)

A CUDA version of the engine in [tiles.rs](../viewer/source/src/tiles.rs): the same 75 x 75 blocks, the same 30 generation steps, and the same
result, cell for cell. It is a command-line program for now, not connected to the viewer.

**Status:** the algorithm is tested against the original engine on CPU threads, and the CUDA program compiles and links.
**It has not run on a real GPU yet**, so there are no GPU times here, and GPU-only problems are possible.

## Try it

Linux, or Windows with WSL2 (there, the normal Windows NVIDIA driver is enough; do not install a driver inside WSL). You need the
[CUDA toolkit](https://developer.nvidia.com/cuda-downloads) for `nvcc`. Then, in this folder:

    nvidia-smi                                                # does the system see the GPU?
    make
    ./test.sh cuda                                            # is every cell right?
    ./clife_gpu ../patterns/tetris.mc --pictures 5 --screen   # play
    (cd ../viewer/source && cargo build --release) && ./bench.sh   # GPU against CPU, writes bench.txt

Without a GPU, `./test.sh` runs the same source on CPU threads. All options are shown by `./clife_gpu`. By default it takes 85% of the free GPU memory.

## Why it is built like this

HashLife is a bad fit for a GPU, and it helps to see why in numbers. Going breadth-first (all nodes of one level at once) is exact and does no extra
work, but each half step needs the result of the one before. So a step is a long chain of phases that must wait for each other, and
most are narrow. Counted on the CPU:

| Step | phases in the chain | results | results per phase |
| ---- | ------------------- | ------- | ----------------- |
| Tetris, first 3.9 million generations  | 86,399 | 2,811,432 | 33 |
| Tetris, second 3.9 million generations | 39,279 | 566,666   | 14 |
| cube, first 2.0 million generations    | 31,799 | 3,045,528 | 96 |
| raycaster, second 0.5 million generations | 9,229 | 110,101 | 12 |
| raycaster, picture 1 (503 million generations) | 2,589,728 | 48,198,983 | 19 |
| raycaster, picture 4 (503 million generations) | 948,520 | 9,354,258 | 10 |

A GPU wants many thousands of independent items. Starting a kernel for each phase takes longer than the CPU needs for the whole phase. Moving
only the blocks of cells to the GPU does not help either: they are 3 to 5% of the results in these steps, and arrive a few at a time.

So:

- **One kernel runs the whole recursion** ([engine.h](engine.h)), with its stack of phases in shared memory. Nothing goes back to the host in between.
- **One block of 256 threads leads** and does narrow phases alone, because threads of a block can wait for each other cheaply.
- **Wide phases are shared**: all other blocks take chunks of them (`--wide`, `--wide-leaf`).
- Nodes are 32 bytes with 32-bit numbers instead of pointers, in one table. The hash table is lock-free, with chains and compare-and-swap.
- The kernel returns every 200 ms (`--slice`) and continues where it was, so a driver does not stop it for taking too long.
- When the table is full, the host downloads it, keeps the field and the newest results, and uploads it again.

## What to expect

The number to beat, on a 4-core 2.3 GHz server CPU, for one picture of Tetris:

|         | picture 1 | picture 2 | picture 3 | picture 4 | picture 5 |
| ------- | --------- | --------- | --------- | --------- | --------- |
| 1 core  | 4.5 s     | 0.80 s    | 0.25 s    | 0.34 s    | 0.24 s    |
| 4 cores | 1.6 s     | 0.34 s    | 0.12 s    | 0.14 s    | 0.11 s    |

And of the raycaster:

|         | picture 1 | picture 2 | picture 3 | picture 4 | picture 5 |
| ------- | --------- | --------- | --------- | --------- | --------- |
| 1 core  | 39.5 s    | 1.2 s     | 6.7 s     | 7.9 s     | 8.7 s     |
| 2 cores | 20.6 s    | 0.7 s     | 3.6 s     | 4.3 s     | 4.3 s     |
| 4 cores | 11.0 s    | 0.5 s     | 2.3 s     | 2.7 s     | 2.7 s     |

To match 4 cores on picture 4, a GPU has less than 3 microseconds per phase, and each phase is three rounds of dependent memory reads.

The later pictures are almost only waiting: short chains of memory reads, one after the other, which a CPU does several times faster than a GPU.
Expect the CPU to win those. The GPU has its best chance in the first picture and in large, busy patterns such as the cube. `bench.sh` finds out.

## Where a GPU could really win

- **Many runs at once.** Ten or a hundred copies of a circuit with different inputs make every phase wider.
  Measured with pictures 2 to 8 of the raycaster as one batch: 27 results per phase instead of 10, in 2.1 million phases instead of 5.8 million. They
  shared no work with each other. It needs patterns that start at different places of the tour, which the compiler cannot make yet.
- **Larger circuits**, for the same reason.
- **Compute shaders** (any GPU): a shader has no guarantee that work groups can wait for each other, which sharing wide phases needs. The one-block
  mode (`--blocks 1`) does not need that, so its times on a real GPU decide whether a port is worth it.
