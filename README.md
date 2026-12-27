# Clife, C programs converted into logic circuits in Conway's Game of Life

Clife is a compiler pipeline that turns programs written in a subset of C into self-contained circuits made of Conway's Game of Life cells, with a built-in display also made of cells.

![Raycaster in Conway's Game of Life](docs/raycaster.gif)


<p align="left"><em>Above: A simplified raycaster somewhat resembling Doom, recorded in real time on a Lenovo Legion Pro 7 Gen 10, 24 cores: about 2 to 3 seconds per "frame". The player key inputs are currently hardcoded, not interactive.</em></p>

<p align="center">
  <img src="docs/tetris_life.gif" width="23%" alt="Tetris running in Life">
  <img src="docs/fire_life.gif" width="37%" alt="the fire running in Life">
  <img src="docs/cube_life.gif" width="36.7%" alt="the cube running in Life">
</p>
<p align="center"><em>Tetris, a fire and a cube, made in the same way. Seen from far away, and speeded up. Tetris is technically playable in real time (5+ frames per second depending on machine, currently no interactive input is wired) </em></p>

The programmable "display" also lives in Game of life, it is made of cells. The final .mc is self-contained, this means it can be opened, for example in Golly, but it would be much slower (and possibly hangig), this repo provides two viewers that are much faster on these patterns: a program for Linux, and a web page. Both reuse [gol_engines](https://github.com/das67333/gol_engines), an existing Game of Life simulator, for ordinary patterns, and add a custom HashLife for these circuits. The web page contains the same Rust simulation code as the program, compiled to WebAssembly. 



A WIP pipeline version 2 with a memory is in progress, increasing options of what's possible, and has drawn its [first picture of a Doom-format level](#work-in-progress-version-2):

<p align="center">
  <a href="#work-in-progress-version-2"><img src="docs/level.png" width="45%" alt="the first room of a Doom-format level in Life"></a>
</p>

**Want to run it?** From the root of the repo, on 64-bit Linux (x86-64), or Windows with WSL:

    chmod +x viewer/life-multicore
    ./viewer/life-multicore patterns/tetris.mc

Or open `viewer/life-web.html` in a browser and drop in `patterns/tetris.mc`. In either viewer, enter `19660800` into **Picture every**, select **Screen: measured greys** and press **Play**. See [part 7](#7-the-programs) for the other patterns.

There is some amazing previous work that this project reused parts and ideas from, like the [Quest for Tetris](https://codegolf.stackexchange.com/questions/11880), Carlini's blog post [series about circuits in Life](https://nicholas.carlini.com/writing/2020/digital-logic-game-of-life.html), Magnus Myreen and Mario Carneiro's [GOL in GOL in HOL](https://arxiv.org/abs/2504.00263) and its [code](https://github.com/CakeML/game-of-life), and many others (more at the end). Some of the previous work predates the age of AI assistants, so hats off to them. This was a one-person job: the idea, direction and steering are mine, the actual code was AI-written.

## How does it work?

At its core, this is a different computational approach than previous approaches of running programs in Life.

For example, in Quest for Tetris, the team built a computer in life and gave the computer a program.

Here, the main idea was to remove the computer itself, which removes a few layers of abstraction. There is no general-purpose computer stamped in life. No processor fetching instructions, no program in memory. The C code itself is turned into logical gates, forming a circuit, and ultimately "stamped" in life. Here, the circuit *is* the program.

![a raycaster in Life](docs/whole_labelled.png)

## Table of contents

1. [Overview](#1-overview): the approach
2. [Ships, gates and tiles](#2-ships-gates-and-tiles): how anything can be calculated with spaceships
3. [Memory, clock and screen](#3-memory-clock-and-screen): the three bigger components
4. [From C to gates](#4-from-c-to-gates): one small program, followed step by step
5. [From gates to a pattern](#5-from-gates-to-a-pattern): the same program, down to its cells
6. [Running it](#6-running-it-at-acceptable-speed): a Game of Life that is fast enough
7. [The programs](#7-the-programs): quick start, and how Tetris and the raycaster work
8. [Make your own](#8-make-your-own): setup, and which C you can use
9. [Room for improvement](#9-room-for-improvement)
10. [Related work](#10-related-work)
11. [licences](#licences)

# 1: Overview

This work leaves the computer out. If the program says `a + b`, there is an adder at one place in the pattern, and it only ever adds
`a` and `b`. If the program has a variable, there is a piece of memory for exactly that variable. This is how a chip is designed when it only
has one job. The Tetris here, for example, cannot do anything but play Tetris. A different C program will stamp a different circuit.

So the project has two halves that meet in the middle:

- **From below:** what can you build out of Life cells? Signals, gates, memory, a clock, pixels. (parts 2 and 3)
- **From above:** how do you take a C program apart until only such pieces are left? (parts 4 and 5)

### Walkthrough

Between your C file and the pattern, several steps hand their work to each other. Some of them exist already, others were written for this project.
```
                   prog.c
                     |
clang                |   compiles C code to LLVM Intermediate Representation          
c2fsm.py             |   turns the IR into a state machine and writes it as Verilog   
Yosys                |   turns the state machine into logic gates                     
c2life.py            |   removes redundant registers and gates                        
pnr.cpp, pack.py     |   places and routes, measures timing, checks first layout     
flick.cpp            |   finds where extra registers stop the flicker                 
pnr.cpp, pack.py     |   places and routes again with those registers (if they fit)   
pack.py, screen4.py  |   add clock and screen, check, stamp the cells                 
                     v
                   prog.mc     a Game of Life pattern
                     |
the viewer           |   runs Conway's rules                                   
                     v
                   pictures
```
You type one command, `c2mc.py`, and it calls all of them in this order. No program in this list has to know the whole story: clang
knows nothing about Life, and the viewer knows nothing about C.

# 2: Ships, gates and tiles

*The gates in this part were designed by Nicholas Carlini. The files used here are from Magnus Myreen and Mario Carneiro, who proved that they work.
Clife uses fifteen of them, turned them in all directions and tested them (`celllib.py`).*

### A signal

A *lightweight spaceship* is a small pattern of 9 to 12 cells that flies in a straight line. It is our electron, so to speak.

A bit is a stream of places where a ship can be, one place every 60 generations. A ship is there: 1. The place is empty: 0.
60 generations are one **tick**. In a tick a ship flies 30 cells. A stable 1 in a wire is a continuous stream, one ship per tick; a stable 0 is an empty wire. The data wires normally hold one such bit for a whole clock cycle, not one new program bit per tick.

### A wire

There is no wire. A wire is empty space that a ship flies through. It costs no cells at all, it only has to be kept free.

Differently than silicon, we have an advantage in Conway's game of life, two wires can cross at the same place. Ships going east or west and ships going north or south are half a tick apart, so they always miss each
other:

![two wires crossing](docs/cross.gif)

In a real chip, wires that cross need separate layers of metal. Here crossing is free.

### AND

Calculating happens when things collide. This is AND, four copies of it with the four possible inputs. One input comes from
the left, the other from below, and the answer leaves on the right.

![the AND gate](docs/gate_and.gif)

At the bottom right of the tile is a gun. It fires a line of gliders diagonally across the way of the left input.

- Nothing from below: the gliders hit the ships from the left, and nothing gets out. The answer is 0.
- Ships from below: they run into the gliders first. The way is free now, and the ships from the left pass. The answer is 1,
  if there are ships from the left.

### OR

![the OR gate](docs/gate_or.gif)

You would think OR is easier: just let two wires flow together. But then two ships would crash when both inputs are 1. So this gate
stops both streams and builds a fresh ship for the output whenever at least one arrives. That takes several guns, and it shows.

### NOT, splitter and turn

![NOT, splitter and turn](docs/gate_more.gif)

**NOT** has to send ships when nothing arrives. It makes a stream of its own, and each arriving ship stops one ship of it.

A **splitter** makes two streams out of one. In a computer on paper you just draw a second line. Here a ship is one object, and a copy has to be
built.

A **turn** is needed because ships only fly straight ahead. The arriving ship is destroyed and a new one starts in the other direction.
A circuit needs far more turns than gates.

There is also a **half adder** (it adds two bits), a **slow** wire that wastes time on purpose, and a **stop** that swallows a stream which
is no longer needed.

### Tiles

In early versions of this project, there was no automatic placement. The position of each gate had to be found by trial and error, again for every new circuit.

Now an algorithm does that for any circuit (see part 5). It works because all the gates have the same shape, an old trick of chip designers called the *standard cell*. The ones used here were designed by Carlini, in the version by Myreen and Carneiro: squares of 150 x 150 cells, the box you see in the pictures.


Before a tile may be used, `celllib.py` puts it on a test bench, in all four directions. Random bits fly in. The right bits have to come
out, nothing may escape through the sides, and it notes how many ticks the gadget takes. That number matters: in the next part everything
depends on arriving at the right time.

# 3: Memory, clock and screen

*Built from the tiles of part 2. The concepts for register and the clock come from Myreen and Carneiro. The versions here are adapted for this project. (`pack.py`, `pixel4.py`, `screen4.py`)*

### The register: one bit of memory

How do you store something that never stands still? There are a number of approaches, one of them is that you can let it fly in a circle.

Every variable of the program is kept in **registers**, one for each bit. A register is 4 x 4 tiles, and 13 of them are used:

![one register, labelled](docs/register.png)

The loop is at the top right. Ships go round in it, one lap takes 22 ticks (the combined delay through the OR, splitter, turn and AND), and as long as nobody interferes the bit is remembered. To store a
new bit, the clock gives a short signal. While it is on, one AND gate lets the new data into the loop and another AND gate
blocks the old data. The clock stays on for 24 ticks, longer than one complete turn of the 22-tick loop. This allows every old bit slot in the loop to be replaced by the new constant stream. This is the formula of a *gated D latch*:

    loop = (data AND clock)  OR  (loop AND NOT clock)

Here it stores a 1 and later a 0. Data comes in at the top left, the clock at the bottom left, and the stored bit leaves at the top right. Watch
how the data input changes to 0 and nothing happens until the clock comes:

![a register storing 1, then 0](docs/register.gif)

What went wrong previously with this. "Clock" and "NOT clock" take different ways to their AND gates. If one arrives a single tick
later than the other, there is a moment when both gates are closed. That leaves a hole in the stream. The hole is stored, sent out, and
somewhere far away a pixel sees it as a 0. The register has a *slow* wire and a slow turn only for this: both ways now
take exactly the same time. `pack.py` calculates it again for every build, and refuses to continue if it is not exact.

### The clock

The registers need a signal that says "now" again and again.  The clock here is a loop of empty space all the way round the circuit, with 24 ships in it, one behind the other, one ship per tick.

![the clock running round the circuit](docs/clock_lap.gif)

*One lap round the Tetris circuit. Yellow: the ships on the ring, drawn larger. Blue: copies on their way to the registers.*

There is nothing that measures time. The way *is* the time: in Tetris, 8,192 ticks (the time to fly 245,760 cells in a straight line), or 491,520 generations per lap.

At the top of the ring is a splitter. Each time the ships pass, a copy turns off into the circuit, and is split again and again until every
register has got one. The originals fly on for the next lap. The copies arrive at different times because the branches have different lengths. `pack.py` calculates these times and checks both that the previous result arrives before each register opens and that the next result cannot arrive while it is still open. It adds delay lines where a short path would otherwise change the data too early.

![the splitter](docs/clock_near.gif)

How long must a lap be? Longer than the slowest way through the circuit, or a register would store an answer that is not ready yet. In
this project's Tetris, the slowest way takes 3,320 ticks, so 8,192 is more than enough. Why not less, then? Because it is a power of two, and the
simulator in part 6 likes those. The next smaller one, 4,096 ticks, is not possible with this clock: a ring that goes all the way round this circuit cannot be that short.

The clock period is chosen separately for each circuit. The units:

| Unit | Meaning |
| --- | --- |
| Generation | One application of Conway's rules |
| Tick | 60 generations, one spaceship slot on a wire |
| Clock cycle | One lap of the clock ring (8,192 ticks in Tetris; 16,384 in the raycaster) |
| Picture | A number of clock cycles (40 in Tetris; 512 in the raycaster) |

A folded track at the top, going just left and right, would likely be cleaner and simpler. Perhaps it's an idea for the next iteration.

### The pixel

The intention here was that the screen should be something you can *see* directly in the pattern, and that is programmable from the C code: it should
behave like a real programmable display. Life has only two colours, so a pixel has to be large, and its brightness comes from how many cells are inside it.

So the baseline was the [OTCA metapixel](https://conwaylife.com/wiki/OTCA_metapixel). But in this case a "pixel" has a different job: it doesn't need to look at its
neighbours, it has to change only when the program tells it to. So there are some changes:

- **four shades** instead of on and off, with three separate sets of streams;
- **memory**, so a pixel keeps its shade until the program sends a new one;
- **wires for rows and columns**, so the circuit can "draw" on the screen.

![a pixel in its four shades](docs/pixels.png)

Each pixel has two registers, so it remembers one of four shades. The first bit controls the outer ring, the second controls the inner ring, and an AND of the two controls the third ring. Around it are three rings of splitters. When a ring is
switched on, each of its splitters throws a stream of ships across the pixel, and a stop on the other side catches it.

| Shade | Rings that are on               |
| ----- | ------------------------------- |
| black | none                            |
| dark  | the outer one: a few lines      |
| light | the inner one: a coarse grid    |
| white | all three: lines close together |

The intention is that if you zoom out and the lines melt together into grey (but how that is done, depends on what program is used to step and render the pattern). The viewer's **measured greys** do the same with numbers: they count the living
cells inside each pixel and show that share as a shade.

One pixel is 13,500 x 14,100 cells, 90 tiles wide. That sounds like madness, but part 6 shows why size is almost free. A pixel
that does not change is very cheap to advance once its repeated evolution is cached.

A program does not switch pixels one by one. It sends a whole column at once, with this function:

```c
void screen2(unsigned x, unsigned lo, unsigned hi);   /* column x; bit y of lo and of hi is the shade of pixel y */
```

What connects the circuit to the display? both sides use the same agreed list of places on the circuit's right edge, like a plug and a socket. A screen of 8 x 8 pixels has 24 of them: 2 for each row and 1 for each column.
The 64 pixels share these wires: a row wire carries the shade past all pixels of its row, and a column wire tells its pixels "now!".
So the picture is drawn one column at a time, and each pixel remembers its shade.

![the shades go on the row wires, and one column at a time takes them](docs/screen_idea.gif)

*Yellow: row wires. Blue: the column that is told "now!".*

![one pixel storing its shade](docs/screen_near.gif)

*The same in the real pattern, for one pixel.*

![the raycaster drawing its first picture](docs/screen_far.gif)

*The first picture of the raycaster, from far away.*

# 4: From C to gates

Now from the other side. Here is a complete program, [bar.c](compiler/examples/bar.c). It moves a white bar across a screen of 8 x 8 pixels, for ever.
We follow it from here to the last cell.

```c
void screen2(unsigned x, unsigned lo, unsigned hi);
void tick(void);

void main_(void) {
  unsigned char bar = 0;
  for (;;) {
    for (unsigned char x = 0; x < 8; x++)
      screen2(x, x == bar ? 0xFF : 0, x == bar ? 0xFF : 0);    /* in the column of the bar: white. Else: black */
    bar = (bar + 1) & 7;
    for (unsigned char n = 7; n; n--) tick();                  /* let the last column appear */
  }
}
```

### Why a loop is a problem

A C program whose corresponding machine code is run in a computer, is a list of things to do one after the other. A circuit has no "one after the other", a circuit is a lower level of abstraction than a general purpose computer. All its gates work all the time, at
the same time.

One way out of this is to unroll. Copy the inside of a loop once for each round, and let the first copy feed the second. This was the first (failed) approach, it does work for small calculations. But 40 screen columns with a long loop inside each give a gigantic circuit, and a game that runs for ever
would need an infinite one.

Another way is to build the inside of a loop **once**, and use it again and again. For that the machine needs memory, and it
needs to know where it is. That is the approach of this project.

### clang takes the C apart

clang is a C compiler, halfway through its work, clang has a version of the program in which each line does one tiny thing. It is the LLVM IR, the intermediate representation. Normally clang
 then goes on and makes instructions for a processor, but we don't let it go that far. Here is a simplified illustration of the IR:

```
for.body:
  %cmp6 = icmp eq i32 %x, %bar               compare x with bar
  %cond = select i1 %cmp6, i32 255, i32 0    if equal take 255, else 0
  call void @screen2(%x, %cond, %cond)       draw the column
  %next = add i32 %x, 1                      add 1 to x
  %cmp  = icmp ult i32 %x, 7                 was x below 7?
  br i1 %cmp, label %for.body, label %done   if so, jump back to the top
```

This saves an enormous amount of work. Most of what makes C hard to read for a machine is dealt with already: much of `struct`,
`switch` and pointers is gone.

### c2fsm.py makes a machine out of it

Remember the loop issue? The part above where a loop is a problem because a circuit has no "one after the other" mechanism? c2fsm.py is a custom step: Its job is to ask one question: *at which places can this program be waiting?* It cuts clang's control-flow graph at the entry and at a loop header wherever a backwards edge would otherwise make a cycle. It also puts two cuts after each `screen2` (the line in the C program that says "draw this column", which becomes the part of the circuit that drives the display),
because the screen needs time: one state to signal the write and another to keep the data stable while the pixels latch it. Between two cuts there is no loop left. There are only calculations and choices, and those can be pure gates that a logical circuit with few primitives can handle.

In `bar.c` it finds six places. Apart from initialisation, there is a state for the outer loop, one for the column loop, two for writing and waiting for the screen, and a waiting-loop state. Registers are needed only for values that are still used beyond a cut. Choices inside one state (for example an `if`) become gates that select the next values; a nested loop can have its own cuts. Functions must be inlined by clang.

Now the machine is easy to describe:

- **registers** remember the place, `x`, `bar` and `n`;
- **gates** calculate all the next values from the present ones;
- **the clock** says "now", and all registers take their next value in the same logical clock cycle.

With every clock the machine moves on by one place. Such a thing is the a *state machine*. In this case:

| Clock | Place | x   | bar | What happens                       |
| ----- | ----- | --- | --- | ---------------------------------- |
| 2     | 2     | 0   | 0   | compare: equal                     |
| 3     | 3     | 0   | 0   | column 0 goes to the screen, white |
| 4     | 4     | 0   | 0   | wait while the pixels take it      |
| 5     | 2     | 1   | 0   | compare: not equal                 |
| 6     | 3     | 1   | 0   | column 1 goes to the screen, black |

And `for (;;)` has stopped being a problem. It is just a machine that never reaches an end.

c2fsm.py writes the machine down in Verilog, a language for describing chips:

```verilog
wire        n19 = r1 == r2;                  // r1 is x, r2 is bar: are they equal?
wire [31:0] n20 = n19 ? 32'd255 : 32'd0;     // if so 255, else 0
wire [2:0]  n31 = n3 ? 3'd3 : n30;           // at place 2, go to place 3
```

One thing follows that feels strange at first. Time is now counted in *rounds of loops*, not in instructions. A long formula inside a loop takes no extra
clock. It only takes more gates.

### Yosys makes gates out of the formulas

Yosys is an existing free program that people use to design real chips.

Here, a tile can only do AND, OR, NOT and half adding, so `==` and `?:` are built from those primitives. Two numbers are equal if no bit differs, and that is how
Yosys builds, for example, `x == bar`:

```
d0    = x[0] XOR bar[0]                                 1 if the lowest bits differ
d1    = (x[1] AND NOT bar[1]) OR (bar[1] AND NOT x[1])  the same for the next bit, built in another way
...
white = NOT (d0 OR d1 OR d2 OR ...)                     no difference anywhere: equal
```

For `bar.c` this gives 495 gates and 158 registers.

### c2life.py removes what nobody needs

158 bits of memory for a moving bar is a lot. The reason is that C keeps numbers in 8 or 32 bits, even if they never get past 7. c2life.py finds the registers that are not needed, and removes them.

First it lets the machine run for a while, and looks for registers that never change, or that always have the same value as another one.
That is only a suspicion: perhaps they would differ next week. So it asks an existing **SAT solver**, a program that solves logical puzzles ([Glucose](https://github.com/audemard/glucose), through [PySAT](https://pysathq.github.io/)): "can these registers ever become different?"

The solver has to prove by induction that they can't: the registers start at zero, and if all the guessed equalities hold now, they must still hold after the next clock, for any values of the input pins. If it finds a case where a guess is wrong, that guess is dropped, and it tries again. Only what is proven is used: registers that are always equal become one, and registers that are always zero disappear. Registers that cannot affect an output are removed separately. For example:

```
r1[3] ... r1[31]              = 0              x never gets past 7
scr_bits[8] ... scr_bits[31]  = 0              the screen has only 8 rows
scr_bits[1] ... scr_hi[7]     = scr_bits[0]    all pixels of a column are alike
```

The last line turns sixteen registers into one. The compiler noticed by itself that a vertical bar is a boring picture.

| bar.c           | registers | gates |
| --------------- | --------- | ----- |
| after Yosys     | 158       | 495   |
| after c2life.py | 30        | 183   |

# 5: From gates to a pattern

Now we have a list of all the gates and registers, and how they are connected. Nothing in the list says *where* anything is.

The approach here is the same as in chip design: *place and route*. But the existing tools for it are made for silicon. They do not know wires that cross for free or that signals have to
arrive on the exact tick.

That takes two steps: first find a place for each gate, then draw the wires between them.

### Finding a place for each gate

pnr.cpp, first half.

It starts by scattering the gates at random. Then it tries small changes, millions of them: move a gate, swap two, turn one round. If the wires
get shorter, the change stays.

That alone would get stuck in the first arrangement that looks good. So sometimes a *bad* change is kept too, often at the beginning and hardly ever at the end. The
technique is *simulated annealing*. Wires on the slowest way through the circuit count
extra, because they decide how fast the clock can be.

### Drawing the wires

pnr.cpp second half.

Each wire looks for its shortest way over the map. In the first round all of them may take the same tile, and the good
places are hopelessly crowded. Then prices come in. Whenever two wires want the same tile, that tile gets more expensive in the next round. After some rounds, a wire that
has another way takes it, and the one that really needs the tile keeps it.

This is the result for Tetris, as a map. One coloured square is one tile of 150 x 150 cells.

![the floor plan of Tetris](docs/plan.png)

*Orange: AND. Yellow: OR. Red: NOT. Green: half adders. Purple: registers. Grey: wires, turns and splitters. Blue: the clock, spreading from the ring to every
register. The ring goes on below the picture.*

![the floor plan, closer](docs/plan_near.png)

*Closer. Where two grey lines cross, nothing happens: that is the free crossing from part 2. The purple (the registers) pieces have a strange shape because three of
their 16 tiles are empty, and other wires may use them.*

For `bar.c` it ends like this:

| Tiles                     | Number |
| ------------------------- | ------ |
| wire                      | 7,553  |
| turns                     | 1,024  |
| splitters                 | 300    |
| AND, OR, NOT, half adders | 336    |
| delays and ends           | 35     |

(120 of the 336 are inside the 30 registers, four in each.) Almost everything is wiring. That is true for real chips too.

### Checking the map

pack.py

A single wrong tile among 9,000 would ruin everything, and you would only find out much later. So pack.py forgets how the map
was made. It follows every wire through the tiles, writes down what is *really* connected, and compares that with the list from c2life.py. It also adds
up the ticks on every way. For `bar.c` the slowest takes 1,128. Then it puts the clock ring round the circuit, and works out for each register separately whether its data
is ready when its own copy of the clock arrives.

### Stamping

pack.py and **screen4.py**. The stamps are the tiles from part 2.

The map only says "here an AND, there a turn to the right". For each of those there is a list of living cells. The stamper
goes over the map and copies the right list to each place. A wire needs no stamp, because it is empty. screen4.py adds the pixels in the same way.

For `bar.c` that makes 573,333 living cells. Last of all it puts the 24 ships on the clock ring. That is generation 0, the `.mc` file is
written, and from here on only Conway's rules are at work.

![the Tetris circuit](docs/circuit.png)

*The same Tetris circuit as in the plan, now made of cells: 45,300 x 77,850 of them. On the right, the first rows of the screen begin.*

### And then the bar moves

Let us go back to the first line of the program. `x` flies in circles in its registers, and so does `bar`. Streams of both run into the gates for
`x == bar`. No bit differs, so a stream of ships comes out. It is split up, waits in front of the pixels of column 0, and with the next clock they
let it in. Their rings open, and column 0 turns white. After 32 clocks, 15,728,640 generations, the picture is complete, and the bar has moved on by one.

Every build compares the circuit with the same C program under gcc, and stops if they disagree. The finished patterns were tested in Life too: Tetris ran for 600 pictures without a wrong pixel.

# 6: Running it at acceptable speed

The repo provides a customized **viewer**. Its fast part for these circuits is `tiles.rs`. It looks for enough repetition in 75 x 75 blocks to choose that engine automatically; other patterns run in **gol_engines**, an existing simulator that it contains. The Linux viewer has a `--no-tiles` option to use ordinary HashLife for a direct comparison.

One picture of the raycaster takes 503 million generations of a pattern with tens of millions of living cells. Calculating that cell by cell is hopeless.

There is a way out, by Bill Gosper in the 1980s. HashLife cuts the field into squares. When it has calculated the future of a square, it
remembers it. Whenever it meets the same square again, anywhere and at any time, it already knows the answer.

This turns everything upside down. The cost no longer depends on how big the pattern is or how long it runs. It depends on *how many new things happen*. That is why
huge pixels are cheap: HashLife has seen a calm pixel many times before.

So the idea was to look for things that are new without need. There were two.

### Do not flicker

A long sum does not settle at once. The lowest bits are ready first, the carry arrives later, and until then the higher bits change
several times. In an ordinary chip nobody cares. For HashLife every flicker is news.

`flick.cpp` replays the program with the real length of every wire, and finds where it pays to put in a register that opens in the middle of the clock.
Everything behind it sees one clean change. The result is the same, but the first 40 x 30 raycaster became 2.2 times faster.

### Cut along the tiles

Ordinary HashLife cuts into squares of 8, 16, 32, 64, 128... cells. But the tiles are 150 wide. So the cuts go through them at another
place every time, and the same AND gate looks different nearly everywhere.

Counted in a running raycaster:

| Cut into squares of | squares with something in them | different ones |
| ------------------- | ------------------------------ | -------------- |
| 128 x 128 cells     | 72,183                         | 47,912 (66%)   |
| 150 x 150 cells     | 46,257                         | **191** (0.4%) |

At that moment there were only 191 different nonempty tiles, but ordinary HashLife cannot exploit that repetition as well with its usual cuts.

An idea is to squeeze every gadget into 128 cells. The scissors are changed instead. `viewer/source/src/tiles.rs` is a HashLife whose smallest
square is half a tile, 75 x 75 cells, and whose smallest step is 30 generations. The rules of Life are the same.

| first raycaster, 2 cores        | picture 1 | picture 2 | picture 3 |
| ------------------------------- | --------- | --------- | --------- |
| ordinary HashLife (gol_engines) | 97 s      | 94 s      | 25 s      |
| cut along the tiles             | 14 s      | 2.5 s     | 2.3 s     |

# 7: The programs

### Quick start

The patterns are in the `patterns` folder. There are two ways to run them:

- **The program**, for 64-bit Linux (x86-64), or Windows with WSL. It uses all physical cores by default, so it is the better choice for the raycaster. Your browser opens by itself (if it does not, open the local address printed in the terminal).

      chmod +x viewer/life-multicore
      ./viewer/life-multicore patterns/tetris.mc

- **The web page**, for any system. Open `viewer/life-web.html` in a browser and drop a pattern on it. It uses one core only, so it is slower.

Then, in both:

1. Type the number from the table below into **Picture every**. It says how many generations the program needs for one picture. For Tetris it is `19660800`.
2. Choose **Screen: measured greys** to see only the screen, or leave it to see the cells.
3. Press **Play**. The first picture takes longer than the next ones.

The `.mc` files can also be opened in Golly, but it will likely hang.

### The examples

Some more C examples, in `compiler/examples`.

| Pattern        | Picture every | Gates | Registers | Clocks per picture |
| -------------- | ------------- | ----- | --------- | ------------------ |
| `tetris.mc`    | 19660800      | 1,423 | 155       | 40                 |
| `raycaster.mc` | 503316480     | 2,294 | 176       | 512                |
| `cube.mc`      | 291962880     | 3,297 | 316       | 297                |
| `fire.mc`      | 255590400     | 1,643 | 248       | 520                |
| `hills.mc`     | 475791360     | 1,964 | 247       | 968                |

More memory helps on long runs: add `--memory 16` to give the Linux viewer a 16 GB engine memory budget (by default it uses about half the available memory). Use `--cores N` to change the number of cores. **Record** saves what you see as a GIF or MP4. The .mc files are about 5.7 MB (Tetris) to 12.4 MB (cube) on disk.

Each of the supplied programs uses a fixed number of clocks per picture, though the number differs from program to program. If they are finished early, they wait. That is what makes one number in **Picture every**
possible. The .mc files do not tell the viewer how often the program draws a picture; it is a general Life viewer, not a program runner. The `#C screen` comment only describes where to measure the screen.

### Tetris

The board has 10 x 18 squares. The obvious way needs 180 registers just to remember it, and a great many gates to find the right square. Memory is the expensive thing here, so Tetris is written around
one question: how little can it remember?

The game is chosen in advance: 30 pieces, and for each one where it should go. It was chosen so that it never leaves a hole. Then
a column is always filled from the bottom up to some height, and ten heights describe the whole board. Ten numbers of four bits: 40 registers instead of 180.

There is a second trick. To read "the height of column `c`" you would need gates that pick one of ten. Instead the ten heights go round in a ring, one step per
column. The program always reads at the same spot, and the right number comes past at the right time:

```c
u8 h = (h1 & 1) | (h2 & 1) << 1 | (h4 & 1) << 2 | (h8 & 1) << 3;       /* read the front of the ring */
h1 = wall ? h1 : h1 >> 1 | (k & 1) << 9;                               /* turn it one step, put the new height in at the back */
```

Full rows are simple too. Without holes, all rows below the lowest column are full.

Moving, turning, falling, landing and clearing rows are really worked out by the circuit. Only the player is missing: his moves are in the pattern from the
start.

### Raycaster

This is how Wolfenstein 3D drew its walls. For each of the 40 columns of the screen, walk along a ray until it hits something. If that was near, draw a tall wall, else a
low one.

The usual formulas divide, and a divider is a big circuit. So the ray takes steps of half a square until the next one would hit a wall. Then it halves the step, three times, to get closer.
That needs only additions and shifts. The height of the wall comes from a table.

The walk through the maze is built in: stop, turn, walk on. The map looks the same after half a turn, so half a tour is enough for an endless one.

### Cube, fire and hills

![cube, fire and hills](docs/demos.png)

A turning cube with shaded sides, a fire made of three waves, and a flight over hills. In the cube, each edge is a straight line, so the next column needs
one addition per edge. All formulas are explained at the top of each file.

# 8: Make your own

Setup on Ubuntu, or Windows with WSL:

    cd compiler
    sudo apt install clang gcc g++ make git zlib1g-dev python3-pip python3-venv
    python3 -m venv venv && . venv/bin/activate
    pip install yowasp-yosys python-sat numpy
    g++ -O3 -march=native -std=c++17 -o pnr pnr.cpp
    g++ -O3 -march=native -ffast-math -o flick flick.cpp
    git clone https://github.com/CakeML/game-of-life

You also need `bgolly`, the command-line program that comes with the [Golly source code](https://golly.sourceforge.io/). Obtain the Golly distribution that includes it, or build it using the instructions in its source archive (`docs/Build.html`). The compiler uses it to create the .mc file and calibrate the display. Supply the path to the executable (an absolute path is easiest). Then:

    python3 c2mc.py examples/bar.c --screen 8x8 -o bar.mc --gates game-of-life/gates --bgolly path/to/bgolly

On a modest 2-core machine, the bar takes about 10 seconds, Tetris (`--screen 12x19`) a minute or two, the raycaster (`--screen 40x30`) about 8 minutes. At the
end it tells you the number for "Picture every". The very first run also tests all gadgets, which takes about 3 minutes more.
Run it inside `compiler`.

What a program can use:

```c
void screen2(unsigned x, unsigned lo, unsigned hi);   /* draw a column in four shades, up to 32 rows */
void tick(void);        /* keeps a loop that only waits: while (n) { n--; tick(); } */
unsigned in(void);      /* a number built into the pattern (c2life.py only) */
void out(unsigned v);   /* print a value (c2life.py only) */
```

### Why does it only support a subset of C?

There is no general-purpose processor behind it, only a fixed circuit, and the memory and logic in this implementation have to be there from the start. The compiler must know the size of everything in advance. Some of the following features could be implemented with additional hardware (such as a bounded stack or memory allocator), but are not supported by this compiler:

- **No `malloc` and no real recursion.** Both would need storage allocated at run time, which this compiler does not implement. (If a function calls itself as the very last thing it does, clang usually turns that into a loop, and then it works.)
- **No pointers to functions.** They mean "jump to the code at this address", but here there is no code in memory and the compiler does not implement indirect calls.
- **No `printf` or other library calls.** There is no operating system or C runtime library. (With some adaptations, however, printf could print text in the display)
- **No `float`.** This would be possible, but produce much bigger circuits, so it was left out.

clang reads the C file first and compiles the C file to LLVM IR, its intermediate representation, in which each instruction performs a single operation. clang itself accepts `float`, `malloc` and all the rest, because they are normal C and it doesn't know that the result will later become a circuit.
So c2fsm.py then goes through those instructions and translates each one into gates or registers. When it meets something it has no translation for, it stops and says what it was.

| Works         |                                                                                       |
| ------------- | ------------------------------------------------------------------------------------- |
| Whole numbers | 8, 16, 32 and 64 bits, signed or not; bit fields, `enum`, `union`                     |
| Arithmetic    | `+ - * / %`, shifts, comparisons, bit operations                                      |
| Arrays        | fixed size; one or two dimensions; global or inside a function; constant tables; text |
| Structs       | also in arrays, and copied as a whole                                                 |
| Pointers      | into arrays, `p++`, one pointer for several arrays, tables of pointers to data        |
| Flow          | `if`, `switch`, `for`, `while`, `do`, `break`, `continue`, `goto`                     |
| Functions     | functions that clang can inline, with arguments, arrays as arguments, `static` variables |

| Refused, with a message                             | Instead                                                        |
| --------------------------------------------------- | -------------------------------------------------------------- |
| `float`, `double`                                   | whole numbers that count, say, 1/64 parts, as in `raycaster.c` |
| `malloc`, arrays whose size is chosen while running | an array of the largest size                                   |
| real recursion                                      | a loop                                                         |
| pointers to functions                               | `switch`                                                       |
| `printf` and other library calls                    | `screen2` (or `out`, with `c2life.py` only)                    |

What a feature *costs* matters more than whether it works. A small test program with an array of N bytes:

| N   | constant table          | array you can change       |
| --- | ----------------------- | -------------------------- |
| 8   | 95 gates, 16 registers  | 933 gates, 91 registers    |
| 16  | 140 gates, 17 registers | 1,594 gates, 155 registers |
| 32  | 219 gates, 18 registers | 2,973 gates, 283 registers |
| 64  | 360 gates, 19 registers | 5,610 gates, 539 registers |

A constant table is only logic. An array you can change needs a register for every bit, plus gates that find the right byte to
read and to write. The whole Tetris is 1,423 gates, so 16 changeable bytes read and written at any place cost more than
the game does. Tetris itself keeps its ten column heights in a ring that turns one step per column: always
reading at the same spot needs no gates to find the place.

Tips that made a real difference:

- Give every variable as few bits as it needs, and mask it: `t = (t + 1) & 31`.
- Loops are kept as loops. Put more work into one round to be faster, less to be smaller.
- Split a long sum over several rounds, like an assembly line. Short sums settle quickly.
- Make every picture take the same time: count the clocks you may use, and wait for the rest.
- Preview with gcc. Write a `screen2` that prints, and look at the picture before building anything.

`compiler/examples/generators` holds the scripts that wrote the tables in `raycaster.c` and `tetris.c`.
`c2life.py` is a step of the pipeline, but it can also be run by itself, to compare a program with gcc or to use the older black-and-white screen.
`examples/small` has programs for it.

# 9: Room for improvement

The current pipeline works, but it is in no way optimal. There is a lot of room for improvement, for example:

- **Input.** Nobody can press a key yet. One wire could be left open at the edge, so that a person can put a ship on it.
- **Memory.** Every bit is a register of 4 x 4 tiles, so a program can only remember tens of bytes. [Version 2](#work-in-progress-version-2) tries a real memory.
- **Functions.** A function that is called in ten places is built ten times. It could be built once and shared.
- **Number sizes.** Numbers often take more bits than they need, unless you limit them by hand in the C code. The compiler could work out more of that by itself.
- **Wires.** A wire carries the same bit for a whole clock. Carlini showed wires that carry eight different bits one after the other, which could make circuits much smaller.
- **Speed.** Only Tetris moves at a pleasant speed.

# 10: Related work


**Machines in Life.** Conway's rules appeared in 1970, and soon after them Gosper's glider gun, the first endless stream of gliders. That is where signals begin.
In 1982 the book *Winning Ways* argued that Life can compute anything, with gliders as bits and collisions as gates. Gosper published HashLife in 1984. Paul Rendell built a real Turing machine in
Life in 2000. In 2006 came Brice Due's OTCA metapixel, a big cell made of small ones. In 2016 Nicolas Loizeau built a [programmable 8-bit computer](https://github.com/nicolasloizeau/gol-computer), and in 2017 a user called dim made a [digital clock](https://hackaday.com/2017/03/11/a-clock-created-with-conways-life).

**The Quest for Tetris** (2017) The reason why one of the demos is Tetris. Its team stacked layers: metapixels, a second automaton (VarLife) on top of them, gates, a processor, an assembly language, and a language of their own. The result can run any program that fits, and a person can play.

**Lisp in Life** (2022), by Hikaru Ikuta, is a [Lisp interpreter running in Life](https://github.com/woodrush/lisp-in-life). It is written in C and compiled for an improved version of the Quest for Tetris computer, and other C programs can be compiled for it too.

**Spaceship circuits.** Nicholas Carlini wrote a [series about circuits in Life](https://nicholas.carlini.com/writing/2020/digital-logic-game-of-life.html), up to a small processor. He designed the gates that this project uses, and their rhythm of 60 generations. In 2025 Magnus Myreen and Mario Carneiro
proved that these gates work, in [GOL in GOL in HOL](https://arxiv.org/abs/2504.00263).

**Tools.** Clife uses the gate files from [CakeML/game-of-life](https://github.com/CakeML/game-of-life), the simulator [gol_engines](https://github.com/das67333/gol_engines) by Suleiman Kazimov, and Golly, Yosys and clang.


## Correctness and verification

Myreen and Carneiro formally verified nearly all of the gadgets used in this pronect, but not in every direction used here, and not the circuits assembled by Clife.

- `c2mc.py` simulates the gate list and compares every column it draws with the native program under gcc, for 3,000 clocks by default (`--clocks` changes this). It refuses to continue if they disagree. `fuzz.py` also compares randomly generated C programs with gcc.
- `celllib.py` tests the gadgets in all four orientations in actual Life and measures their signal delays. The SAT proof in part 4 covers the register equivalences, not the entire C-to-Life translation.
- `pack.py` and `screen4.py` check connectivity and timing. `pack.run` can read the register loops from a running Life pattern and compare them to the logical state at every clock, and `runscreen4.py` can compare the cells of the screen pixels with reference patterns for all four shades. These Life-level checks are separate from the shorter gcc check performed automatically at the start of every build.
- In earlier project tests, Tetris ran for 600 pictures (two games) with no wrong pixels, and the first 50 pictures of the raycaster were checked, as well as a few pictures of cube, fire and hills. The tile-aligned simulator was compared with Golly and ordinary gol_engines, cell for cell, after up to three raycaster pictures. These are test cases, not a proof for every possible circuit.
- In a separate check of the supplied files on a Linux machine, the first two pictures of each of the five patterns were compared with the corresponding C program under gcc: all 9,352 measured pixel shades matched. The two simulator engines were also run for 60 generations from the same Tetris pattern; the complete saved cell fields matched.

## What is in the repo

    patterns/            .mc files ready to run on Conway's game of life programs
    viewer/life-multicore    the viewer, one file, for 64-bit Linux
    viewer/life-web.html     the same viewer inside one web page, for any system
    viewer/source/       the source code of both
    gpu/                 an experiment: the same engine for NVIDIA GPUs (CUDA)
    compiler/            the compiler, with examples
    docs/                pictures for this page


### Work in progress: version 2

![the first room of a level in Doom's map format, in Life](docs/level.png)

*One picture of a level in Doom's map format, 80 x 60 pixels. Top left: the circuit. The rest is the screen.*

Version 2 is not in this repo yet. It is an experiment to see how much bigger the programs can get. What is new:

- **A real memory of 8 KB.** Eight long loops, one for each bit of a byte. Each loop holds 8,192 bits that fly round one behind the other. To read a byte, a single ship is delayed by exactly the right time, so that it meets the right bits when they come by.
- **Smaller circuits.** The compiler moves values between registers less often, and works out simple values again instead of storing them. The raycaster goes from 2,294 to 2,150 gates.
- **A bigger screen.** Up to 64 rows instead of 32.

The picture above is the first test. The map is part of the first level of [Freedoom](https://freedoom.github.io/), a free game for Doom's engine. The program uses the map's own tree to find out which walls are in front, as Doom does, but the drawing code is not Doom's. There are no textures and no monsters, and the walk is fixed.

It takes 10,233 gates, 727 registers and 65,536 clocks for one picture, about 15 minutes on the laptop above. So far only the first picture has been calculated in Life, and all its 4,800 pixels are the same as with gcc.



## Licences

MIT, except:

- `viewer/` is GPL-3.0. It contains a changed copy of gol_engines. Its recording uses the gif crate and Cisco's OpenH264 (BSD-2-Clause).
- `patterns/` are made with the tiles from [CakeML/game-of-life](https://github.com/CakeML/game-of-life), which had no licence file in December 2026. The compiler asks you to download those tiles yourself.