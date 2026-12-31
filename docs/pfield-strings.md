# String p-fields in Csound 7

For `i 1 0 1 "alpha" 42 "beta"`, p4 holds string index 0, p5 holds
the number 42, and p6 holds string index 1. The indices count strings
in the event, including empty strings. The event stores the text as
`alpha\0beta\0`.

## Which strings does an opcode read?

- `strget p6` reads the current value of p6 and looks up its index on
  the running note. A UDO follows its callers to the enclosing note.
  A subinstrument has its own strings.
- `pindex` and `passign` read the original host event, even inside a
  subinstrument. Each init pass receives its event directly, so parallel
  calls to `perf` can initialize different notes at the same time.
- Copying p6 through an i-variable, a numeric array or a UDO copies the
  index. It still needs the same note's strings. To pass the text to a
  new note, resolve it first and pass the string. Writing a number to
  p6 replaces the index.

## Ownership and lookup

The score reader and realtime queues own their event buffers. Before
init, the note copies the strings into private storage. A tie replaces
the list, and a numeric event clears it. The note keeps its strings
through deinit. The engine frees old copies after active callbacks finish.
It clears the current copy before it reuses or destroys the instance.

If the host, a UDO or a subinstrument uses `reinit`, the host saves one
snapshot of its event, including fields beyond the highest direct
p-field reference. They all read that snapshot during reinit. A tie
updates it even when `tigoto` skips a child's init. A queued reinit
keeps the snapshot alive until the child finishes with it.

In `EVTBLK`, `scnt` counts the NUL-terminated strings in `strarg`. A
non-null buffer with a zero count means one string for compatibility.
Callers must supply one terminator per string because the event carries
no byte length. The 16-bit index can address 65,536 strings.

The engine checks the code and index before it walks the list.
`GetArgString` returns NULL for a missing string. In that case `strget`
clears its result. Copy the text from `GetArgString` if you need it
after the note ends or a tie replaces its strings.

Csound 7 encodes each index in a NaN. `passign` and `unschedule` treat
infinity as a number in both precisions. Without a string list, they
also treat NaN as a number. When an event has strings, a numeric NaN
with the same bits as a valid code remains ambiguous.
[Issue #3505](https://github.com/csound/csound/issues/3505)
tracks typed p-fields and removal of this encoding for Csound 8.
