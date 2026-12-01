# Runner optimization opportunities

At commit `02605bf`, the first optimization worth measuring is an index of active instances by object type. Step events, collision queries and `with (obj)` could all use it to avoid scanning an entire room. Binding variable accessors at link time is a smaller VM change that can proceed independently.

The comparisons below identify behavior in the WAD 15 Windows and WAD 17 macOS native runners. The tilemap comparison uses the official HTML5 runner. Reference links resolve in a checkout with the local `references/` directory. The proposals expand on the performance work in the [development roadmap](ROADMAP.md).

## What the samples show

| Sample | Observation | Interpretation |
| --- | --- | --- |
| *Physics Tests*, `room2` | The room places 523 valid instances. Their object definitions, including inherited collision events, yield 1,168 instance/target-object combinations. | With all placed instances active and no creation or destruction, the current inner loop visits 523 × 1,168 = **610,864** candidates per step. Selecting candidates by object type, including descendants, reduces that estimate to **66,868** before spatial filtering. |
| *Sonic Time Twisted 1.1.2* | The disassembly contains **11,783** call sites, of which **10,068** take at least one argument. | Argument storage affects a broad set of call sites. A runtime counter can identify how many of them execute during a typical frame. |

The collision estimate comes from a static scan of 659 room records across 82 packages. It counts visits to the inner loop, including entries that later checks can reject. Both observations describe workload structure. Frame-time savings still need measurement on a fixed replay.

## Instance and VM execution

### 1. Dispatch Step events to eligible instances

The WAD 15 Step handler looks up the object types that implement each Step subtype, then walks their instance lists. A creation counter keeps instances created during dispatch out of that pass. In gmsrunner, Begin Step, Step and End Step each take a snapshot of all active instances. Each candidate then walks its object hierarchy to find the handler. Precompute the effective handler and its defining object for each subtype, and use object-indexed instance lists to dispatch it. Preserve inheritance, event order and the creation cutoff. [Original Step handler](../references/runner-pseudocode/wad-15-windows-runner-x86_64.c#L1028811) · [Current dispatch](../src/vm/vm.cpp#L725) · [Current handler lookup](../src/vm/vm.cpp#L657)

### 2. Narrow collision candidates and reuse bounding boxes

WAD 15 keeps an instance list that includes descendants of a queried object type. Its fast-collision path can also query an R-tree. An instance reuses its bounding box until a change marks it dirty. The current runner scans the room and repeatedly computes bounds for matching candidates. Start with object-indexed candidates and cached bounds, then measure whether a spatial index pays for its update cost. Preserve first-hit and callback order. A query such as `place_meeting(x + 1, y, obj)` must also leave the instance's cached bounds at its actual position intact. [Original object query](../references/runner-pseudocode/wad-15-windows-runner-x86_64.c#L1023183) · [Original spatial query](../references/runner-pseudocode/wad-15-windows-runner-x86_64.c#L1055791) · [Original bounds cache](../references/runner-pseudocode/wad-15-windows-runner-x86_64.c#L907063) · [Current collision loop](../src/runtime/game_runtime.cpp#L641)

### 3. Bind compiled variable accesses to numeric IDs

WAD 17 dispatches built-in reads and writes through a table of accessors indexed by ID. Its local-variable push also takes a numeric ID from the instruction. Our linker already resolves variable references to symbols, but execution recovers the name, compares strings for built-ins and hashes names for locals. Bind built-in accessors on the linked symbol first. Numeric local slots can follow, with names retained for reflection and diagnostics. [Original built-in access](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L664085) · [Original local read](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L212763) · [Current linker](../src/vm/bytecode_linker.cpp#L502) · [Current variable access](../src/vm/vm.cpp#L1648)

### 4. Reuse argument storage for built-in calls

WAD 17 passes the existing argument area directly to the library function and releases argument values afterward. Our VM binds the function ahead of time, but a call with arguments still builds a fresh vector and moves values off the operand stack. Measure allocations per frame, then try reusable storage or a stack-backed argument view. Preserve GML argument order and value lifetimes when a built-in calls back into GML or unwinds an exception. [Original library call](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L216697) · [Current call setup](../src/vm/vm.cpp#L2375)

## Rendering and memory

### 5. Update draw order when depth changes

WAD 15 queues instances whose depth changes and updates the ordered list when the queue has entries. The current single-view render path calls `stable_sort` six times per frame. The room draw list accounts for one sort, Draw Begin and Draw End for two, and the GUI events for three. A maintained order would let a static scene reuse the same ordering across frames. Preserve equal-depth ordering and the point at which a depth change becomes visible to subsequent draws. [Original depth update](../references/runner-pseudocode/wad-15-windows-runner-x86_64.c#L1031645) · [Room sort](../src/runtime/game_runtime.cpp#L1049) · [Draw event sort](../src/vm/vm.cpp#L736)

### 6. Visit only the visible tilemap cells

The official HTML5 runner converts the view rectangle to tile coordinates, accounts for the layer offset and clamps the result to the map. Our renderer walks every row and column for each view, even when the camera covers a small part of the map. Restrict the loops to visible rows and columns, including partially visible edge tiles. Count cells visited per view and compare output while scrolling across tile boundaries. [Official tilemap draw](../references/runner/GameMaker-HTML5/scripts/yyRoom.js#L1965) · [Current tilemap loop](../src/runtime/game_runtime.cpp#L964)

### 7. Budget cyclic garbage collection across frames

WAD 17 selects a generation to collect and uses frame timing to budget GC work. Our VM already releases objects through reference counting. Its cycle collector, however, starts a full mark-and-sweep pass on a game step after 2,048 allocations by default. Measure collection duration and P95/P99 frame times in an allocation-heavy replay before changing the collector. Any incremental design must track reference changes between slices. [Original frame budget](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L205617) · [Original generation selection](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L206831) · [Current collection](../src/vm/yy_object.cpp#L304) · [Current threshold](../src/vm/yy_object.h#L198)

### 8. Load and unload textures by group

WAD 17 exposes texture-group loading and unloading. Our renderer decodes and uploads embedded texture pages during initialization, including pages the first room never draws. Group residency could reduce time to first frame and peak GPU memory for larger packages. Measure those alongside room-transition latency so that deferring an upload does not simply move a startup stall into gameplay. [Original group load](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L333989) · [Original group unload](../references/runner-pseudocode/wad-17-gms2-mac-runner-x86_64.c#L334014) · [Current texture upload](../src/gfx/renderer_2d.cpp#L323)
