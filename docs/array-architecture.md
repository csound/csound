# Array architecture and design notes

A Csound array has one element type and a rectangular shape. Its **rank** is
the number of dimensions. Its **shape** gives the size of each dimension in
order. A vector of length 6 and a 2 × 3 matrix both hold six elements, but
they take different indices.

The **declared rank** is the number of bracket pairs in a declaration.
The **runtime rank** describes the current value. Indexing uses the runtime
shape. The two ranks can differ as soon as the array takes a value.

## Arrays in an orchestra

Both declarations below produce a matrix with two rows and three columns.
With size arguments, [`init`](https://csound.com/manual/opcodes/init/#arrays)
takes one size per dimension. The same rule applies to the classic spellings
`iGrid[] init 2, 3` and `iGrid[][] init 2, 3`.

```csound
instr 1
  grid:i[] = init(2, 3)
  matrix:i[][] = init(2, 3)
  grid[1][2] = 42
  matrix = grid
  prints "rank %d\n", lenarray(matrix, 0)
  prints "rows %d, columns %d\n", lenarray(matrix), lenarray(matrix, 2)
  prints "last cell %d\n", matrix[1][2]
endin
```

Indices start at zero. [`lenarray`](https://csound.com/manual/opcodes/lenarray/)
numbers the dimensions from one and uses zero to ask for the rank. Here
`lenarray(matrix)` returns 2, the length of the first dimension. To read a
cell, supply one index per dimension. Use `getrow(matrix, 1)` to read the
second row. A single index on a matrix does not select a row or a cell.

### Reshaping and passing an array to a UDO

An array, including its shape, counts as one argument to a user-defined
opcode (UDO). This UDO accepts a vector or a matrix through `i[]`.

```csound
opcode RankOf(x:i[]):i
  xout lenarray(x, 0)
endop

instr 1
  values:i[] = fillarray(0, 1, 2, 3, 4, 5)
  prints "rank %d, fourth element %d\n", RankOf(values), values[3]
  reshapearray(values, 2, 3)
  prints "rank %d, second row starts at %d\n", RankOf(values), values[1][0]
  reshapearray(values, 3, 2)
  prints "rank %d, second row starts at %d\n", RankOf(values), values[1][0]
endin
```

[`reshapearray`](https://csound.com/manual/opcodes/reshapearray/) changes
the shape in place at init time. It keeps the element count and order.
`RankOf` returns 1, 2 and 2. The second row starts at 3 in the 2 × 3
matrix and at 2 in the 3 × 2 matrix.

Both [classic UDOs](../tests/commandline/test_udo_2d_array.csd) and
[function-style UDOs](../tests/commandline/arrays/test_annotation_function_rank.csd)
allow multiple bracket pairs. Prefer `i[]` for an array of i-rate numbers.
Writing `i[][]` can show that you expect a matrix, but Csound still accepts
a vector.
If a UDO needs a matrix, check `lenarray(x, 0)` before using two indices.
Also check the sizes before reading a particular cell.

An input to a [function-style UDO](https://csound.com/manual/opcodes/opcode/)
can refer to the caller's array. Reshaping that input can change what the
caller sees. A classic UDO that reads an i-rate array with `xin` works on a
copy. State whether a UDO changes its input and which shape it returns.

## Where the declaration matters

The [compiler](../Engine/csound_orc_semantics.c) counts the bracket pairs in
`resolve_type_annotation`. It records the count in `CS_VARIABLE.dimensions`
and rejects a second typed declaration with a different rank in the same
scope. [`array_init_memory`](../Engine/csound_standard_types.c) copies that
count into `ARRAYDAT.dimensions` when it sets up the variable.

- **Initialization.** [`array_init`](../OOps/array_ops.c) sets the runtime
  rank from the number of size arguments. This can replace the initial count.
- **Assignment.** For an i-rate matrix `m`, the direct copy `dst:i[][] = m`
  works. With `dst:i[] = m`, `tabcopy1` sees a destination of rank 1 and
  reports a mismatch. Initializing `dst:i[] = init(2, 3)` first makes
  `dst = m` work. The [annotation tests](../tests/commandline/arrays/test_annotation_rank.csd)
  exercise direct copies for this reason.

## Choosing an overload

[PR #3840][overloads] implements the [rule proposed in #3411][rule].
The compiler distinguishes a scalar from an array and checks the element
type and rate. It ignores rank for both input and output arrays, including
when it infers the result of a nested call.

```csound
opcode Which(x:k[]):i
  xout 2
endop

opcode Which(x:i[]):i
  xout 1
endop

instr 1
  grid:i[] = init(2, 3)
  matrix:i[][] = init(2, 3)
  prints "overloads %d and %d\n", Which(grid), Which(matrix)
endin
```

With this rule the example prints `overloads 1 and 1` in either definition
order. Both arrays have i-rate elements. Csound can pass either array to
the k-rate overload, but the i-rate overload needs no conversion.

Before this change the compiler counted brackets when it looked for an
exact match, then ignored them when it tried conversions. That gave
`overloads 1 and 2` in the order above. Reversing the definitions gave
`overloads 1 and 1`.

Two declarations or two definitions with the same name cannot differ only
in the rank of an input or output. For example, defining both `Which(x:i[]):i` and
`Which(x:i[][]):i` gives a compile error. Use distinct names or check
`lenarray(x, 0)` inside one UDO.

### Forward declarations and live redefinition

A `declare` and its definition describe one UDO. For example,
`declare CopyGrid(x:i[]):i[]` and `opcode CopyGrid(x:i[][]):i[][]` agree.
The number and order of arguments, element types and rates must match.
The bracket counts may differ on both inputs and outputs.

When the definition arrives, [`add_udo_definition`](../Engine/symbtab.c)
keeps the opcode entry so earlier calls still refer to it. It records
the definition's signature and rebuilds the argument pools with those
dimensions. Exact registry lookups and live replacements then use the
definition's bracket counts. In this example a later replacement must
use `i[][]` for both the input and the output.

## Storage and indexing

[`ARRAYDAT`](../include/csoundCore.h) describes one flat buffer of element
slots. A matrix does not allocate a separate array for each row.

| Field | Meaning |
| --- | --- |
| `dimensions`, `sizes` | Runtime rank and the length of each dimension |
| `arrayType`, `arrayMemberSize` | Element type and byte distance between successive elements |
| `data` | Start of the element data |
| `allocated`, `storage` | Bytes the array owns and the engine's record of shared storage |

[Array access](../OOps/array_ops.c) checks the number of indices and each
axis bound. Starting with zero, it computes
`index = index * sizes[d] + subscript[d]` for each dimension in order.
The last index varies fastest. For a matrix, the element index is
`row * columns + column`. Multiply that index by `arrayMemberSize` to
get the byte offset from `data`. In a 2 × 3 matrix,
`[1][0]` selects slot 3. Csound rejects `[0][3]` even though the arithmetic
alone would give the same offset.

An i-rate or k-rate number occupies one `cs_float`. An audio element holds
a block of samples. A 2 × 3 audio array has six elements at any block size.
When [a UDO copies audio](../Engine/udo.c) across a change of local `ksmps`,
it keeps the shape and uses the receiving instrument's block size.
[The audio UDO example](../tests/commandline/test_arrays_in_udo.csd) passes
a matrix through `a[]` input and output signatures at two local block sizes.

### Writing an opcode or host

The [registrations for `getrow`](../Opcodes/arrays.c) use `i[]` for both the
array input and the result of the i-rate form. `rows_init` checks for
rank 2 and creates a vector as long as a row. Check what the operation
requires even when the signature matches.

Use the helpers in [`arrays.h`](../include/arrays.h) for native opcodes.

- `csound_array_member_count` multiplies the sizes and checks for overflow.
  `csound_array_allocation_size` converts that count to bytes. A view can
  have elements even when `allocated` is zero.
- At init time, use `tabinit_like_context` to match another array's shape
  in the receiving instrument. `tabinit` takes a single size and does not
  set the sizes of a matrix. Check the return value before writing.
- Before a direct write to potentially shared data, call
  `csound_array_prepare_opcode_write` and handle failure. Use the type's
  copy and cleanup callbacks for managed elements such as strings and
  structs. [Reshaping](../Opcodes/emugens/emugens.c) can fail if live views
  depend on the owner's dimension storage.

Hosts can query an array channel with `csoundArrayDataType`,
`csoundArrayDataDimensions` and `csoundArrayDataSizes` from
[`csound.h`](../include/csound.h). Check the returned shape even after
`csoundInitArrayChannel`. An existing initialized channel keeps its shape.

## Design history

### Declaring and constructing arrays

In 2013 Steven Yi [“made arrays work with multiple dimensions”][multi].
The same change [counted brackets in declarations][decl] and [took the
runtime rank from the size arguments][init]. The [argument checker][match]
already skipped bracket counts in March 2013. In 2014 Yi added a
[test for a UDO with a `k[][]` input][udo].

In 2015, Csound briefly restricted `fillarray` to vectors. [Joachim
Heintz warned][fill] that “we would break existing csd files, and get
less than we have now.” [Victor Lazzarini restored support for
matrices][restore].

### What a signature promises

In 2020, [Victor Lazzarini gave `init` separate signatures][typed-init]
for `i[]`, `k[]`, `a[]` and `S[]`. In [#1369][victor]
he described the assumption behind that change and said he had yet to
verify it.

> Dimensionality is a property of the object when constructed, and so the parser does not get in the way of it.

[Nate Whetsell asked][question] whether `k[]` meant “an array of k‑rate
scalars of any dimension”. [John ffitch answered][yes] “yes”.
[Lazzarini also explained][checks] where the checks belong.

> The opcodes should check that they can deal with the input and output arrays they are passed.

### Changing rank and preserving annotations

By 2018 [`reshapearray` could convert between vectors and matrices][reshape].
The [2025 extension][reshape-nd] allowed “any multidimensional shape as
long as the number of elements is the same”.

In [#3411][issue], Pasquale Mainolfi reported that `dst:i[][] = iSrc`
lost a bracket pair. [#3420][parser] fixed the parser in 2026. The
[original proposal][policy] drew a distinction between the fix and a
change to the language.

> The PR leaves the broader runtime rank rules open.

[#3421][proposal] proposed keeping the declared rank for the lifetime of a
variable and adding `[*]` for UDOs that accept any rank. That would change
existing uses of `init`, in-place reshape and UDO signatures shown here.
In support of fixed ranks, [Steven Yi noted][separate] that “Runtime
sizes do not require runtime rank”. When designing a UDO, ask three
separate questions.

- Which ranks does it accept?
- Does the output keep the input's rank?
- Can the UDO change the rank of the caller's array?

[multi]: https://github.com/csound/csound/commit/1fffb7a0ab7d04ae1a7cd3bd258228604a7ef27b
[decl]: https://github.com/csound/csound/blob/1fffb7a0ab7d04ae1a7cd3bd258228604a7ef27b/Engine/csound_orc_compile.c#L1615-L1630
[init]: https://github.com/csound/csound/blob/1fffb7a0ab7d04ae1a7cd3bd258228604a7ef27b/Opcodes/arrays.c#L65-L77
[match]: https://github.com/csound/csound/blob/bc20cf2ffc9aef7d785de3fc88bcc3d40a2d3d77/Engine/csound_orc_semantics.c#L239-L267
[udo]: https://github.com/csound/csound/commit/369aba2903d7c3ca2ab1bb846e632ee35dd57b3b
[fill]: https://github.com/csound/csound/issues/439#issuecomment-89016219
[restore]: https://github.com/csound/csound/issues/439#issuecomment-89017793
[typed-init]: https://github.com/csound/csound/commit/1e64bf60c65cd0bf63e2b6e05f019cfeacaca9ee
[question]: https://github.com/csound/csound/issues/1369#issuecomment-675568446
[victor]: https://github.com/csound/csound/issues/1369#issuecomment-675332445
[yes]: https://github.com/csound/csound/issues/1369#issuecomment-675642371
[checks]: https://github.com/csound/csound/issues/1369#issuecomment-675561293
[reshape]: https://github.com/csound/csound/commit/be054856fd3daa335e3b6b6ad653a2e008efc71d
[reshape-nd]: https://github.com/csound/csound/commit/5c9e9cb685cbf6d282d8cc0f8e297809754c473d
[parser]: https://github.com/csound/csound/pull/3420
[issue]: https://github.com/csound/csound/issues/3411
[rule]: https://github.com/csound/csound/issues/3411#issuecomment-8218798682
[overloads]: https://github.com/csound/csound/pull/3840
[policy]: https://github.com/csound/csound/issues/3411#issuecomment-6153287181
[proposal]: https://github.com/csound/csound/pull/3421
[separate]: https://github.com/csound/csound/pull/3421#issuecomment-6198912031
