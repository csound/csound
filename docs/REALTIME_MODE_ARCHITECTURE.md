# Real-time mode architecture

Real-time performance must finish each audio block before its deadline. Keep
work on the performance thread bounded, and move work that can wait to setup,
an appropriate worker, or shutdown. This applies to host callbacks and opcode
performance routines as well as the engine.

This document describes the design rules and the limits of the current
implementation. It does not claim that every opcode or API call is safe for
an audio callback. Read the contract for each call in
[csound.h](../include/csound.h), and check the path that executes it.

Three properties need separate checks:

- **Thread safety:** may this call overlap another call or performance?
- **Real-time safety:** can it finish without allocation, blocking I/O,
  waiting for another thread, or an unbounded amount of work?
- **Completion and lifetime:** has the work run, and who still uses its data?

A mutex can make a call thread-safe while making it unsuitable for audio
processing. An async call can return before completion while still allocating
on its caller. A pointer can remain valid while its contents change elsewhere.

## Mode selection

`--realtime` selects Csound's real-time mode. Engine code reads
`csound->oparms->realtime`. Plugins can read the flag through `GetOParms()`.
Hosts can set `--realtime` with `csoundSetOption()` before starting Csound.
Check this mode flag when guarding a compatibility fallback. Audio-device
output such as `-odac` alone does not select it, and a host can use real-time
mode without opening a Csound audio device.

Real-time event delivery is also distinct from `--realtime`. For example,
calling `csoundStart()` before compiling selects the scoreless performance
flow described in `csound.h`. It does not by itself select the background init
mode. Likewise, the `async` argument on an API call selects that call's queue
path, not the engine mode.

Check startup results and platform support. The background init path needs
working threads, atomics, and the required lock backend. Some builds reject
that path or warn and leave `--realtime` disabled. The checks live in
[argdecode.c](../Top/argdecode.c), [main.c](../Top/main.c), and
[musmon.c](../Engine/musmon.c). A host still has audio deadlines when the flag
is off.

### Subnormal arithmetic

On x86 builds with SSE, set `--preserve-subnormals` before compiling to
preserve subnormal inputs and results. Hosts can set it with `csoundSetOption()`.
The option clears the two flush-to-zero flags while preserving the rounding
mode. Other targets keep their platform's floating-point mode.

The option takes effect on the thread that reads it and on the thread that
calls `csoundStart()`. Csound also applies it when its performance, init, and
file workers start. The setting survives `csoundReset()`. Floating-point mode
belongs to a thread and affects other code on that thread. A host that renders
on a separate thread it owns must configure that thread's mode directly.

Csound keeps its usual performance settings by default. Processing subnormal
values can cost more CPU when preservation is enabled.

## Performance ownership and lifetime

Use one host performance thread per Csound instance. Do not overlap calls to
`csoundPerformKsmps()` or re-enter performance from a Csound callback. The
active-render check rejects nested rendering. It does not serialize two
callers. Internal multicore rendering does not change this host contract.
See [csound_perf.c](../Top/csound_perf.c) and
[PR #3434](https://github.com/csound/csound/pull/3434).

The host owns the order of setup, rendering, and teardown:

1. Create the instance, set options and callbacks, and prepare storage before
   performance. Follow the chosen compile/start sequence in `csound.h`.
2. During performance, use only calls whose contracts allow that overlap.
   Write the `csoundGetSpin()` buffer before a block and read
   `csoundGetSpout()` after it. These are engine working buffers, not a queue
   for another thread.
3. Stop host submissions and rendering before reset or destruction. If using
   `CsoundPerformanceThread`, stop and join it before destroying its Csound
   instance. Keep callback functions and their user data alive through cleanup.
4. After reset, obtain engine-owned buffers and channel/table pointers again.
   Callback reset rules vary: keyboard and readline callbacks, for example,
   survive reset.

Unlinking an instrument or replacing a callback does not prove that no thread
still uses it. Engine retirement must account for active init work and readers
in the current render interval before freeing or reusing storage. See the
instance state and retirement comments in [insert.c](../Engine/insert.c).

## Locks and work on the performance thread

Do not fix an API race by adding a blocking lock to the performance path.
Prefer a clear caller restriction, preparation before performance, or a queue
with explicit ownership and failure behavior. A low-priority thread can hold
a lock while the audio thread needs it, causing a missed deadline.

`csoundPerformKsmps()` takes `API_lock` outside `--realtime` mode and omits it
in that mode. The presence of `API_lock` elsewhere therefore does not make an
arbitrary call safe during realtime rendering. The table-copy helpers in
[threadsafe.c](../Top/threadsafe.c) explicitly forbid taking the init mutex
on the audio side, even with a try-lock: the Bela path cannot use it there.
See [PR #3432](https://github.com/csound/csound/pull/3432).

Existing channel, allocation, and instance locks are not permission to add
more waits. Nor does a name such as `csoundSpinLock` prove real-time safety:
[threads.c](../Top/threads.c) uses different primitives on different systems,
including `os_unfair_lock` on modern macOS. Check the actual backend, all lock
holders, and how contention ends. Keep user callbacks and slow destruction
outside internal lock sections.

The asynchronous `diskin2` path shows the intended division: performance posts
a stop flag. Workers handle registry changes and deferred closes. Do not move
file close, worker joins, or registry locks back to the audio side. See
[diskin2.c](../OOps/diskin2.c) and
[PR #3238](https://github.com/csound/csound/pull/3238). The earlier
[PR #2609](https://github.com/csound/csound/pull/2609) records how joining a
worker while holding the allocation lock caused a deadlock.

## Queues and execution threads

These queues have different consumers and completion rules:

| Path | Where the work runs | Limit to keep in mind |
| --- | --- | --- |
| Async engine API requests | `message_dequeue()` during a control period | Submission may allocate. Acceptance does not mean completion. |
| Realtime allocation/init queue | `event_insert_thread()` | Init, reinit, and compiled-state merge can finish after later audio blocks. |
| Realtime message output | The init worker drains formatted messages | Output can be dropped. It must not make the audio producer wait. |
| `CsoundPerformanceThread` commands | The wrapper's performance thread, before rendering a block | This separate queue uses locks and can execute expensive host requests. |

### Engine API queue

[threadsafe.c](../Top/threadsafe.c) reserves slots and publishes each complete
payload with a readiness flag. Submission bounds both capacity and reservation
attempts. The audio consumer snapshots the end of the queue and stops at an
unpublished head. It never waits for a delayed producer. Requests added during
the drain wait for a later control period. Preserve those limits when changing
the queue. Draining until producers stop can starve audio.

The submitting thread allocates and copies payloads and reclaims old slot
payloads. Thus `async = 1` is not a promise that submission is safe in a strict
audio callback. Concurrent async submission needs the atomic backend. Without
it, submissions and performance must not overlap.

For `csoundEvent()`, `csoundEventString()`, and the async table-copy calls,
check `csoundGetAsyncStatus()` if rejection matters. A full or unavailable
queue can reject work, and the warning occurs at most once per instance
between resets. Success means **queued**, not run. The status belongs to the
instance, not to a request or thread. Csound's UDP input and host callbacks
can also change it. A lock around host calls cannot coordinate Csound's UDP
producer. Hosts with several submitting threads must coordinate a submission
and its status check. A rejection can call the message handler inside that
submission, so a host lock used there must allow re-entry. Such a
lock belongs off the audio path. See `csound.h` and
[PR #3524](https://github.com/csound/csound/pull/3524).

`csoundEvent()` does nothing before `csoundStart()`. Before start, use
`csoundEventString(..., async = 0)` to add score text. After start it schedules
realtime events. Async `csoundCompileCSD()` can also set the status when it
queues score text, but leaves it unchanged if it queues none. Read the return
value and the score-submission status for their separate purposes.

Payload ownership differs by call:

| Async call | Data the queue keeps | Caller obligation |
| --- | --- | --- |
| `csoundEvent()` | A copy of the p-fields | Check acceptance. Do not infer that the note has started. |
| `csoundEventString()` | A copy of the string | Check acceptance. Parsing and scheduling happen later. |
| `csoundTableCopyIn()` | The source address | Keep the full table plus guard point valid and unchanged until the copy runs. |
| `csoundTableCopyOut()` | The destination address | Reserve the full table length, excluding the guard point, and do not access it concurrently with the copy. |

For table copies, also keep the engine table storage valid and prevent
concurrent table changes until the copy completes. A missing table when the
request runs produces no copy. The async status is not a buffer-release signal.
Do not use it to free or reuse a borrowed buffer. Synchronous table copies in
`--realtime` mode take no mutex and must not overlap rendering, table changes,
or other host table copies. `csoundGetTable()` and `csoundGetTableArgs()`, and
the pointers they return, are not thread-safe.

Queueing safely and scheduling at the intended musical time are separate
problems. Use the event API's time rules and the engine's clock. Do not assume
that a host thread submits at an exact block boundary. This distinction also
appears in the older [issue #772](https://github.com/csound/csound/issues/772).
Use the current headers for API names and contracts.

### Background init and compilation

In `--realtime` mode, the init worker handles queued instrument allocation,
init/reinit work, and merges of newly compiled state. Rendering checks instance
readiness instead of waiting for init to finish. Preserve readiness and
turnoff state together: an instance that expires during init must not later
become runnable. See [insert.c](../Engine/insert.c) and
[PR #3434](https://github.com/csound/csound/pull/3434).

`csoundCompileOrc(..., async = 1)` still parses and compiles on the caller.
When adding code to a running engine, it queues the merge. In `--realtime`
mode the init worker performs that merge and its global init work. Outside
that mode, `message_dequeue()` performs the merge on the performing thread, so
its length adds to one audio block. The caller first runs
`prepare_templates()`, which sets the variable offsets and connects the
arguments that name an instrument's own variables. Anything looked up in the
live engine waits for the merge: another queued compile may add or replace it
first. Keep new per-instrument work on the caller's side of that line if it
needs only the new code. The merge still classifies UDO rates, builds their
rewire plans, frees replaced definitions and runs the global init code.
With `--enable-jit`, the caller also makes the machine code, and the merge checks
that it still holds; see [jit-compiler.md](jit-compiler.md#which-thread-compiles).
Outside `--realtime`, `compilestr`, `compileorc` and `evalstr` called from a
note compile entirely on the performing thread. Check the call's return
value for queue rejection. Do not move compilation into an audio callback
because the argument says `async`. See
[csound_orc_compile.c](../Engine/csound_orc_compile.c) and
[PR #2590](https://github.com/csound/csound/pull/2590).

Until its merge, a compile must not change what notes can reach. The parser
registers a UDO definition at once, but the merge alone sets its body
(`OPCODINFO.ip`), its rate (`OENTRY.perf`), and its rewire plan, in
`publish_udos()`. A definition with no body is not in service: calls go through
`OPCODINFO.latest`, the newest merged one.

Each UDO registration has its own slot above the numbered instruments.
A merge appends new slots, including reservations for pending definitions.
A replacement gets its own slot. Bound calls keep their existing definition
and new calls follow the latest merged definition. If the numbered instrument
range grows into a UDO slot, the engine moves that UDO and updates its active
and reusable instances. Cleanup still visits UDOs in registration list order,
independently of their slot numbers.

Host threads may compile on one instance at the same time. Each parse keeps its
text, its macros, and its error count to itself; the macros it defines or
removes reach later parses when it is over. What they share has two locks:

- `live_tables_lock()` guards one access to the opcode table or to the live
  variable, constant, or string pool. It is a spinlock, taken last. Under it,
  call only the table and the allocator.
- `compile_tables_lock()` guards the few longer steps: macros, file names, and
  struct types. It is the mutex that merges and note inits hold, and in plain
  mode the one a performance holds for each block. Never hold it for a whole
  compile, since the performing thread would wait. Do not take it for each
  name either, since a compile beside a busy performance would then wait for
  most of a second.

The first compile is the exception. It builds the engine's own state in place,
so until it is done each parse and compile runs alone, under that mutex
(`first_compile_begin()`). No performance runs yet that could wait for it.
The global code of compiles from before the start runs under that mutex too
(`init0_pending()`), at the start or for a `csoundEvalCode()` before it.

Running out of memory jumps out of a parse or a compile. Each
`compile_tables_lock()` therefore gets a `TABLES_HOLD` from its caller's stack,
and `csoundLongJmp()` releases the holds taken since the call it lands in
began, and the spinlock if this thread has it. The function that took a hold
must also release it.

A parse that fails takes back the struct types it added, but another parse may
have found one by then. A type belongs to the parses that define it. When the
last of them fails, the type stays until no parse or compile is running
(`csound->openCompiles`). The same holds for a compile that a merge refuses, so
its struct types are committed only once the merge has accepted it.

Any thread may walk the struct types with no lock. A definition builds its types
in a private list and links them into the shared pool in one step, once their
members are resolved. A type taken out of the pool keeps its name and its link
until the engine is reset.

Two compiles that were queued together cannot see each other's globals. A merge
refuses the whole compile, with an error, if a global it declares is live with
another type. An explicit array type must match the rank of the live array,
even if the same parse first introduced the array implicitly. A performance-only
array read passed to a UDO also requires a performance pass. The compiler
records those calls so the merge can check them against intervening UDO
redefinitions before publishing any part of the compile.

Redefining a UDO can give it performance code that it lacked when its callers
were compiled. The merge scans UDO registrations in alternating directions
until no more callers gain a performance pass. This lets a change travel up
a chain whether callers or callees were declared first. The registry mutex
protects the link to the next newer registration. `csound->udoPerfChanges`
tells a reused note to link its performance chain again. A note that is
playing keeps its current chain until it ends, even across a tie.

An array or member read used only at init may now be needed in performance.
After specializing getters, the compiler records their consumers, enclosing
statements and replacement entries on the instrument definition. The merge
checks those entries after publishing the new UDO rates. It walks the uses
backwards so a member read can enable its own inputs in the same pass.
Instrument aliases share these records, which retire with the definition.
With GNU atomic builtins the merge uses one release fence before storing
the replacement pointers. Each acquire in `text_entry()` that sees a new
pointer also sees the work that prepared its entry. Readers can observe
individual replacements while the merge is in progress.

The init worker takes `init_pass_threadlock` before `alloc_spinlock` where
both are needed. It releases the allocation lock around user init code,
which may acquire that lock itself. Preserve this order and the scope of
each lock. On shutdown, close admission before joining the worker, drain
accepted init work, then free its queues. These are internal worker rules,
not permission to wait from a performance callback. See
[PR #3430](https://github.com/csound/csound/pull/3430) for queue shutdown.

The audio thread walks the active notes while the init worker and the host add
to them, and it takes no lock for that. Fill in a note before linking it, write
the link with `PUBLISH()` and read it with `LOAD_LINK()`. An opcode such as
`turnoff2` can also unlink a note at the same moment as the init worker links
one. Hold `instance_list_lock()` for every change to the active, scheduled-end,
and MIDI key chains. It is a spinlock that cannot be taken twice, so release it
before turning a note off or calling the host. Use the accessors in
[engine_clock.h](../H/engine_clock.h) for the clocks and the engine status, too:
they are plain reads and writes on the usual processors.

The same lock covers two more things that the audio thread and the init worker
share:

- **The instrument table.** A merge changes `instrtxtp`, its size, and its
  entries under the lock, and passes the note counts of an old definition on to
  the new one in the same step. A caller that holds neither the init mutex nor
  `alloc_spinlock` must read the table under the lock too, for instance with
  `instr_is_defined()`. For a note, use `ip->instr`: its number can lead to
  another definition by now. Without `--realtime` and `-j` there is no such lock.
  A host can still send an event between two blocks while another thread
  compiles, so `instr_table_lock()` takes the short tables lock there.
- **When a note ends.** `offtim`, `offbet`, `xtratim`, and `relesing` can be set
  by the note's init and by a turnoff at the same moment. Publish changes to a
  live note's end with `publish_note_end()` under the lock. A renderer uses
  `note_end_time()` and reads the release flag with `ATOMIC_GET8()`. An immediate
  turnoff stops counting the note at once. If another thread is rendering
  it, leave the release duration and the note's resources intact until that
  thread has finished the block.

Whoever claims a note for a turnoff also owns its place in the chain of note
ends. It ends the note, or puts it back in the chain before it lets go of the
claim, under the lock. It makes the claim under the lock as well, so a `reinit`
on another thread of `-j` finds the note before its release or in it. `async_instance_lock` may be taken inside this lock, never
the other way round.

An event can continue a held note (a tie). Its init must not run while a thread
still renders that note. Each performing thread therefore shows the note it
renders (`csound->renderedNotes`), and the JIT each of those that it renders together.
The init worker takes the note out of
performance and, if it is one of those, lets go of its locks and waits until it
no longer is. If the note has been
turned off by then, it goes on with its release, and the event starts a new one.

A queued reinit clears `actflg`, but the note is not over. A turnoff or the
note's end in the meantime is kept in `turnoff_pending` until the reinit ends.
The same goes for a turnoff during a tie: the note sounded before, so its release
is heard.

### Message output

The realtime log path in [insert.c](../Engine/insert.c) copies formatted text
into a fixed queue. A producer makes one attempt to claim it and drops output
on contention or lack of space. The worker calls the saved host output
handler without holding the queue lock and bounds each drain so a callback
that logs again cannot keep it there forever. Shutdown joins the worker before
restoring callbacks and freeing the queue. Late output must not bypass that
queue and call host logging on the audio producer.

Register output handlers before starting. Keep them alive through shutdown,
and do not assume messages always arrive on the UI thread or only one thread.
Copy text that must outlive the callback. Logging is not a reliable command
or completion channel: realtime output can be truncated or dropped. The
current behavior has regression coverage in
[realtime_logging_test.cpp](../tests/c/realtime_logging_test.cpp).

### Performance-thread wrapper

`CsoundPerformanceThread` has its own command queue, separate from the engine
API and init queues. Its `CompileOrc()` command calls synchronous compilation
on the performance thread. `EvalCode()` and requested callbacks run there too.
Moving a call into this queue prevents some host-thread races but does not
remove its cost from the audio schedule. The process callback runs before each
rendered block. See [csPerfThread.cpp](../Top/csPerfThread.cpp).

While performance continues, `FlushMessageQueue()` waits until the wrapper
queue is empty and no queued command or its callback is in flight. Exit can
discard pending commands, so a completed flush does not prove they all ran.
It is not a barrier for engine async requests, background init work, the
process callback, or the next audio block. Never flush, join or destroy the
object from the performance thread. Called there, `FlushMessageQueue()` and
`Join()` are ignored, and `csoundDestroyPerformanceThread()` only stops the
performance, each with a warning the first time; a C++ `delete` there cannot
be refused. `Stop()` queues a stop. `Join()` waits for exit, and is not
thread-safe: one thread at a time joins or destroys the object.
Follow the contracts in
[csPerfThread.hpp](../include/csPerfThread.hpp).

## Host callbacks

Each callback needs an execution-thread, re-entry, and lifetime contract.
Keeping a function pointer alive does not make callback registration or
removal thread-safe.

- Keyboard callbacks run from input-consuming opcodes during performance.
  The current list walker in [csound.c](../Top/csound.c) does not support
  concurrent mutation or mutation from inside a keyboard callback. Register,
  re-register, or remove callbacks while performance is stopped, or at a host
  boundary where no callback walk can run. Self-removal can free the very entry
  the walker will next read. The discussion in
  [PR #3631](https://github.com/csound/csound/pull/3631#issuecomment-6739759454)
  rejects adding a performance-thread lock. It does not establish a new
  thread-safe removal API.
- Readline callbacks can run on the audio thread. Do not block, call UI code,
  or re-enter Csound from them except through `csoundReadlineSubmit()`. The
  prompt is valid only during the callback. Queue any UI work in the host.
  Serialize the setter and submissions with performance/reset as `csound.h`
  requires.
- Keep function pointers, language-binding callback objects, and user data
  alive for every possible call, including one already in flight. Replacing a
  callback does not wait for such a call to return. For example, the
  performance-thread wrapper snapshots its process callback under a lock and
  invokes it after releasing the lock. The binding fixes in
  [PR #3594](https://github.com/csound/csound/pull/3594) and
  [PR #3613](https://github.com/csound/csound/pull/3613) preserve callback
  objects. They do not make arbitrary host data access safe.

## Channels and shared data

Channel APIs have their own synchronization. They do not rely on `API_lock`
or the engine API queue. Prefer the typed channel APIs when sharing values,
but check their allocation and locking costs before calling them from audio.
`csoundGetChannelPtr()` can create a channel. Set up channels and reserve their
storage before performance where possible.

Direct access through a channel pointer is not inherently thread-safe.
Follow `csound.h`: use the supported atomic operations for control values,
and channel locks for audio/string data. Keep locked copies short, with no
allocation, I/O, or callbacks while holding the lock. Audio buffers need room
for `ksmps` values. Do not wrap a getter that takes the channel lock inside
another acquisition of that lock.

String sizing needs special care. `csoundGetChannelDatasize()` followed by
`csoundGetStringChannel()` is unsafe if another writer can grow the string
between calls: the getter has no destination-size argument. The header gives
a bounded-copy example using a preallocated buffer under the channel lock.
The lock does not protect orchestra assignments to a variable exported with
`chnexport`. See [PR #3586](https://github.com/csound/csound/pull/3586).

Managed values need more than a byte-copy rule. `csoundSetChannel()` can run a
type's allocating `copyValue` while holding the destination lock. Its source
needs separate protection if it is live engine data. `csoundGetChannel()`
returns engine-owned storage whose changing contents still need protection.
String setters can also reallocate. Do not treat these calls as safe for the
performance thread merely because they serialize a write.

The channel binding cache in [bus.c](../OOps/bus.c) avoids repeated registry
lookups for unchanged opcode channel names. A name change can still need a
locked lookup, and value locks remain. Preserve that distinction when
extending the cache. See [PR #3508](https://github.com/csound/csound/pull/3508).

## Allocation and array capacity

Keep heap allocation, reallocation, and freeing out of new performance paths:
an allocator can block or move memory, even when a request looks small.
Reserve storage during initialization and reuse it during performance.

An array's logical length and reserved capacity are separate. Performance
code may change the length within the existing capacity. If the requested
result needs more space, report a performance error before copying data or
publishing the larger length. Real-time code must not fall back to `ReAlloc`,
`tabinit`, or another helper that can allocate storage. Cloning shared storage
has the same restriction.

The helpers in [arrays.h](../include/arrays.h) make this distinction:

- `tabinit` and `ArrayEnsureCapacity` can allocate storage.
- `tabcheck` checks capacity and write access without allowing allocation.
  It reports an error when either check fails.

Allocating on another thread needs a separate design for ownership, lifetime,
and when the new storage becomes available. The performance callback must not
wait for that allocation.

### Storage reused during performance

The [score reader](../Engine/rdscor.c) uses one p-field buffer per engine
across events and rewinds. Its first read allocates storage. Wider events can
grow it, and later reads clear the retained capacity. A note that needs the
values after dispatch must copy them.

The [init queue](../Engine/insert.c) stores p1 through p7 inline, along with
the unused p0. Each copy from producer to queue to worker must point into the
destination's own storage. Wider events and string arguments still need heap
storage. The [scheduler](../Engine/musmon.c) separately recycles event nodes
and keeps their p-field capacity across shorter events. Creating a node or
growing its storage can still allocate.

[Auxiliary buffers](../Engine/auxfd.c) can retain their largest allocation
until the owning instance releases it. A smaller request updates `size` and
`endp` to the requested extent. Reuse clears that extent, including any bytes
exposed by regrowth. A stricter alignment can require a replacement.

For [`sprintfk`](../OOps/str_ops.c), formats up to 255 bytes fit in local
scratch. Longer formats with arguments use temporary heap storage. The
formatted result can also grow independently of the format length.

### Compatibility outside real-time mode

Keep any exception local to the opcode that needs it. `slicearray` preserves
its earlier growth behavior only when `--realtime` is off. It warns on the
first growth after initialization. With `--realtime`, the same request fails
if the output lacks capacity. This exception does not permit other opcodes to
grow arrays during performance. See the compatibility report in
[issue #3551](https://github.com/csound/csound/issues/3551) and its fix in
[PR #3552](https://github.com/csound/csound/pull/3552).

Users can reserve output space for their largest expected slice:

```csound
; giLast will range from 0 to 2, so reserve three elements.
aSlice[] init 3
aSlice slicearray gaClear, 0, giLast
```

The slice can then change length without growing its buffer. Choose a realistic
maximum: reserving an entire large source for every small slice can waste
memory across many voices.

The k-rate-bounds overloads of `slicearray` (`k[]kJp`, `a[]kJp`, `S[]kJp`)
never grow their output during performance, even outside `--realtime`.
Preallocate the output for the largest slice; a larger request fails with
`Array too small` instead of reallocating.

`slicearray` rereads its i-rate bounds during performance. It does not freeze
them at initialization. Another note's init pass can change a directly supplied
global such as `giLast`. Document this behavior and the capacity requirement
when explaining the opcode.

When changing these paths, check both modes. A real-time growth request must
fail before reaching an allocating helper. A preallocated output must still
work. Cover any supported non-real-time fallback separately.

### Shared array views

`sliceview` is the non-copying counterpart of `slicearray`. It creates a
contiguous one-dimensional view into an existing array's buffer. The view is a
non-owning `ARRAYDAT` (`allocated == 0`) whose `data` points at the first
selected element and whose `sizes[0]` is its own length. The private
array-storage sidecar records the owner and counts live views.

- Element writes through either side are visible through the other.
- A view's capacity is its own length. It cannot be grown implicitly.
- An owner with live views cannot be reinitialized, replaced, or grown in a way
  that reallocates its buffer. The request fails rather than detaching views.
- Freeing the owner does not free the buffer while views exist. The sidecar
  keeps it alive until the last view is freed.
- Whole-array assignment to a view variable rebinds it to the source array, so
  later element writes through the variable reach the new source. Assigning to
  a variable that is not a view still copies ordinarily and independently. A
  rebinding assignment releases the opcode's claim on that variable, so a
  `sliceview` perf callback stops re-establishing its old range.
- Views are contiguous, one-dimensional arrays of `i`, `k`, `a`, `S`, or
  `Complex` elements. User-defined struct element arrays are not supported yet.
- A new-style pass-by-reference UDO that forwards the view as an array argument
  writes through. Classic `xin`/`xout` UDOs receive an independent copy, as
  usual. Audio arrays keep the established rate-conversion copy rules.
- K-rate bounds update only the descriptor, never allocate.
- A zero-length view stays zero-length: indexing it is refused rather than
  inferring one element from the absent allocation.
- A source with live views cannot itself become another view's destination.

A `sliceview` opcode is marked `VIEWW`. The DAG treats a global array source as
written as well as read, and keys global array dependencies by the storage
sidecar. A global struct-member array keeps its parent key and also contributes
the member's sidecar key once a view exists, so a direct member writer and the
view user still conflict. Instruments that share a view or its owner are
therefore ordered without serializing unrelated instruments. Regression
coverage lives in
[test_sliceview_write_through.csd](../tests/commandline/test_sliceview_write_through.csd),
[test_sliceview_k_rate.csd](../tests/commandline/test_sliceview_k_rate.csd),
[test_sliceview_types.csd](../tests/commandline/test_sliceview_types.csd),
[test_sliceview_complex.csd](../tests/commandline/test_sliceview_complex.csd),
[test_sliceview_lifetime.csd](../tests/commandline/test_sliceview_lifetime.csd),
[test_sliceview_multithread_realtime.csd](../tests/commandline/test_sliceview_multithread_realtime.csd),
[test_sliceview_struct_member_realtime.csd](../tests/commandline/test_sliceview_struct_member_realtime.csd),
[test_sliceview_empty_access_refused.csd](../tests/commandline/test_sliceview_empty_access_refused.csd),
[test_sliceview_replace_source_refused.csd](../tests/commandline/test_sliceview_replace_source_refused.csd),
[test_sliceview_reshape_refused.csd](../tests/commandline/test_sliceview_reshape_refused.csd),
[test_sliceview_rebind_shared.csd](../tests/commandline/test_sliceview_rebind_shared.csd),
[test_sliceview_audio_rebind.csd](../tests/commandline/test_sliceview_audio_rebind.csd),
[test_sliceview_udo_write_through.csd](../tests/commandline/test_sliceview_udo_write_through.csd),
[test_sliceview_udo_classic_copy.csd](../tests/commandline/test_sliceview_udo_classic_copy.csd),
and [sliceview_test.cpp](../tests/c/sliceview_test.cpp).

## Reviewing a change

Trace the callers as well as the function being changed. Record which thread
runs each path, which data it owns, and when another thread can use or release
that data. Check normal operation, full queues, delayed init, callback
re-entry, errors, turnoff, reset, and shutdown. A successful uncontended run
does not check the failure path that could block audio.

Follow the [API and ABI compatibility rules](ABI_API_COMPATIBILITY.md) when
adding engine state. Existing private `CSOUND` fields must keep their layout.
Append new private fields only at the end of the entire private data section.
Do not place new queue, lock, or callback fields beside related existing
members if that shifts their offsets. Add plugin function-table entries
through reserved slots so the private section keeps its starting offset.

Keep API comments and this document aligned when changing a contract. Useful
regressions to read or extend include
[realtime_queue_test.cpp](../tests/c/realtime_queue_test.cpp),
[realtime_readiness_test.cpp](../tests/c/realtime_readiness_test.cpp),
[realtime_chain_test.cpp](../tests/c/realtime_chain_test.cpp),
[perfthread_test.cpp](../tests/c/perfthread_test.cpp),
[channel_binding_test.cpp](../tests/c/channel_binding_test.cpp), and
[slicearray_test.cpp](../tests/c/slicearray_test.cpp).
