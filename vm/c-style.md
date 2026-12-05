# C coding rules

**Status: agreed on 2026-12-04.** `tests/c_style.py` checks them. All files have their layout. Those that don't follow the other rules yet are in a list there, and new files have to follow them.

They apply to all C code of this repository: the VM, the HALs, the storage journal and the TF-M partitions. The C tests in `vm/c/test/` only have their layout: their numbers are test data, and naming them wouldn't make the tests clearer. Code from other projects isn't covered.

**The aim:** a C programmer who doesn't know the project can read a function from top to bottom once, and say what it does and how it fails. When a rule works against that aim in some place, the aim wins (CS-40).

**The numbers below are guidelines, not walls.** A function can go over one for a good reason, and a comment then says what it is (CS-40). "It was easier" isn't one.

**The base** is [Zephyr's C style](https://docs.zephyrproject.org/latest/contribute/style/code.html), which is the [Linux kernel's](https://docs.kernel.org/process/coding-style.html) with a few changes. What they say holds here unless a rule below says otherwise. Section 8 lists where we differ. The rules below either repeat the points that matter most, or are ours.

## 1. Simple

**CS-1 One job.** A function does one thing, and its name says it. If the name needs an "and", there are two functions.

**CS-2 Short.** Aim for a body of at most 50 lines. Most functions should have fewer than 25. A longer one is fine when splitting it would make it harder to follow, such as a `switch` with many simple cases, or a sequence of steps that only make sense together.

**CS-3 Flat.** Inside the body, blocks should nest at most two deep: an `if` in a loop, for example. Deeper code usually wants to be a function of its own.

**CS-4 Failures first.** Check what can be wrong, return at once, and go on with the normal path unindented. No `else` after a `return`, `break`, `continue` or `goto`.

**CS-5 Low complexity.** A function's cognitive complexity, as clang-tidy counts it, should stay under 25.

**CS-6 Few things to remember.** Aim for at most 5 parameters and 10 local variables. Values that always travel together become a struct. A cryptographic call has the parameters its operation has, even if that's more than 5.

**CS-7 Simple expressions.** A condition has at most three parts. A longer one becomes a function, or a `bool` with a name. The operator `?:` is for one simple choice between two values, and is never nested.

**CS-8 One topic per file.** A source file covers one topic and has no more than about 600 lines.

## 2. Not dense

**CS-9 One statement per line.** The same goes for declarations and struct members: one per line.

**CS-10 One effect per statement.** No assignment inside a condition or another expression, no `a = b = c`, and no comma operator. `++` and `--` stand alone, or in a `for`.

**CS-11 Braces always,** for single statements too.

**CS-12 Paragraphs.** Blank lines separate the steps of a function, as paragraphs do in text. A call and the check of its result belong together.

**CS-13 Width.** Lines have at most 120 columns, with tabs of 8. Code that doesn't fit is usually nested too deep or does too much at once.

## 3. Names

**CS-14 Whole words.** `sector_count`, not `n_sec`. A name says what a thing is, in the words of the specification where it has some. `snake_case` for everything but constants, which are `UPPER_CASE`.

**CS-15 No single letters.** No names of one or two letters, except:
- `i` and `j`, for the index of a short loop;
- the abbreviations in this table, and no others. A new one is added here first.

| Abbreviation | Meaning |
|---|---|
| `vm`, `hal`, `id`, `ctx` | the VM, the HAL, an identifier, a caller's context |
| `pc`, `sp`, `fp` | the VM's program counter, stack pointer and frame pointer |
| `crc`, `iv`, `mac`, `aead`, `ecdh` | the terms of cryptography and storage |
| `psa`, `tlv`, `der`, `cbor` | the names of standards |
| `src`, `dst`, `len`, `max`, `min` | as in the C library |

**CS-16 Functions are verbs, predicates are questions.** `erase_sector()`, `is_log_sector()`. A `bool` reads as a statement: `is_open`, `has_failed`.

**CS-17 Units.** A number that could be taken for something else says what it counts: `length_bytes`, `sector_index`.

**CS-18 Prefixes.** Every name visible outside its file starts with `cl_`, and its macros with `CL_`. Functions private to a file are `static` and have no prefix.

## 4. Numbers and macros

**CS-19 No magic numbers.** Every number has a name, except 0 and 1. The shifts and masks of byte order are written once, in helper functions such as `get_le32()`, and nowhere else.

**CS-20 Enums for sets.** Related constants, such as opcodes, states and record types, are an `enum`. Offsets and sizes of a stored or transmitted format are named constants next to each other, with a reference to the rule that defines the format.

**CS-21 Derived, not repeated.** `sizeof buffer`, not its size again.

**CS-22 Functions, not macros.** Use a `static inline` function wherever one can do the job.

**CS-23 `TRY` is the only hidden exit.** `TRY(call)` leaves the function if the call fails, and passes the failure on. It stands alone on its line. It's defined once for each type of result: at the top of the file that uses it, or in the header that several files share. No other macro contains a `return`, `goto`, `break` or `continue`, except the interpreter's `PUSH` and `POP`, which are `TRY` around a stack operation. A function that has something to undo on failure writes its checks out instead (CS-30).

## 5. Types and errors

**CS-24 Typedefs** name structs, enums and function pointers: `cl_vm`, `cl_trap`. A pointer is never hidden in one: it's `cl_vm *vm`.

**CS-25 Fixed widths.** `uint8_t` to `uint64_t` for data, `size_t` for sizes in memory, `bool` for truth. A conversion that can lose bits is written as a cast, after a check that it doesn't.

**CS-26 Initialised and local.** A variable is declared in the smallest block that uses it, and has a value before it's read. It's declared where it gets its first value, when that isn't the result of a checked call.

**CS-27 `const` wherever it holds,** for pointer parameters and tables in particular.

**CS-28 Conditions are truth values.** Compare a number with 0 and a pointer with `NULL`. Only a `bool` stands alone.

**CS-29 Check every result,** with `TRY` or in the statement after the call. One that is ignored on purpose is cast to `(void)`, with a comment that says why.

**CS-30 Cleanup in one place.** A function that must undo something on failure jumps forward to one label at its end, named after what it does, such as `out_abort_update`. Without cleanup, it returns directly.

**CS-31 `switch`.** It has a `default`. A case that falls through into the next says so in a comment.

## 6. Safe on a small device

**CS-32 No heap, no recursion, no variable-length arrays** in code that runs on a device. A buffer of more than 128 bytes isn't a local variable.

**CS-33 Check, then compute.** A length or an offset from outside is checked before it's used, in a form that can't overflow: `length > size - offset`, after `offset <= size`.

**CS-34 No mutable globals** in the VM, the HALs and the journal. Their state is in a struct that the caller owns.

**CS-35 Portable C11.** No compiler extensions, except behind a macro in one header. The code compiles without warnings on every compiler in CI, and a warning is never switched off to get there.

## 7. Comments

**CS-36 Why, not what.** The code says what it does. A comment gives the reason, the constraint or the danger.

**CS-37 Public functions** have a `/** */` comment in the header. It says what the function does, what each parameter is, what it returns, and what state it leaves after a failure. A private function has one or two sentences, unless its name says it all.

**CS-38 Rule references come last.** A comment can be understood without looking up the rule, and then names it: `/* A failed copy is erased before the next try (JNL-10). */`

**CS-39 C89 comments,** `/* */`, as full sentences. They stand on their own lines, above what they describe. No banners made of dashes: a file that needs them is two files.

**CS-40 Exceptions** are rare and visible. The code says in a comment which rule it breaks and why, in the marker for the tools. It stands on the line above: `/* NOLINTNEXTLINE(readability-function-size): the steps only make sense together. */`. The name in brackets is clang-tidy's check, or the rule's number for a check of our own, such as `CS-3`.

## 8. Where we differ from Zephyr and the kernel

| Rule | There | Here |
|---|---|---|
| CS-15 Names of one or two letters | Short names for locals are recommended, such as `tmp` | Only loop indexes and a fixed list |
| CS-2, CS-3, CS-5, CS-6 Guidelines | Advice: one or two screenfuls, three levels of indentation, 5 to 10 locals | Similar numbers, which a tool checks. Going over one takes a reason in a comment |
| CS-13 Width | 100 columns | 120 columns |
| CS-23 `TRY` | The kernel's guide advises against macros that leave the function | One such macro, always with the same name |
| CS-24 Typedefs | Not for structs and enums | For structs and enums, never for pointers |
| CS-28 Conditions | `if (!ptr)` is common in the kernel. Zephyr's coding guidelines ask for Boolean conditions | Always a comparison, or a `bool` |
| CS-13 Formatting | clang-format helps, and the written rules win | What clang-format makes is the format, so nobody has to discuss it |

The kernel's script `checkpatch` isn't used. It doesn't run on Windows, and it checks much that only concerns the kernel.

## 9. How the rules are checked

`tests/c_style.py`, part of the quick run of `tests/run_checks.py`, checks these:

| By | Rules |
|---|---|
| clang-format, with `vm/.clang-format` | The layout: CS-11, CS-13, and statements in CS-9 |
| clang-tidy, with `vm/.clang-tidy` | CS-2, CS-4, CS-5, CS-14 for upper and lower case, CS-15, CS-19, CS-29, CS-31, recursion and variable-length arrays in CS-32, the number of locals in CS-6, nested choices in CS-7, declarations in CS-9, and assignments in conditions in CS-10 |
| Checks of our own | CS-3, CS-23, CS-39, CS-40, comments and long words over the width in CS-13, struct members in CS-9 and CS-15, and pointers in CS-24 |
| The compilers, with warnings as errors | CS-35 |
| A reader | The rest: one job, good names, useful comments, and conditions as truth values |

clang-tidy reports a function from 9 parameters on, not from 6, because a cryptographic call needs up to 8. It also counts a local in each `TRY`, which a reader doesn't see. `tests/c_style.py` subtracts them, and reports a function only if it has too many locals without them.

TF-M's checkout isn't there when the check runs, so its code is compiled for clang-tidy with Mbed TLS's PSA headers and small stand-ins for the headers of TF-M and of its platform, in `tests/testdata/c-style/tfm/`.

Both tools come with `uv sync`, at fixed versions, because each version of clang-format lays code out a little differently. To lay a file out, run `uv run python -I tests/c_style.py . --fix-layout <file>`. An editor that uses clang-format finds the configuration by itself, but may have another version.

## 10. An example

A function of the storage journal as it was first written:

```c
/* Whether n bytes at two places of the flash are equal. */
static cl_journal_status same(cl_journal *j, uint32_t a, uint32_t b, uint32_t n, bool *eq) {
    uint8_t x[32], y[32];
    *eq = true;
    for (uint32_t o = 0; o < n; o += 32) {
        uint32_t k = n - o < 32 ? n - o : 32;
        TRY(rd(j, a + o, x, k)); TRY(rd(j, b + o, y, k));
        if (memcmp(x, y, k) != 0) { *eq = false; return CL_JOURNAL_OK; }
    }
    return CL_JOURNAL_OK;
}
```

The same function by these rules:

```c
#define COMPARE_CHUNK_SIZE 32U

/* Compares two ranges of the flash, a chunk at a time, to keep the stack small. */
static cl_journal_status flash_ranges_equal(cl_journal *journal, uint32_t first_address, uint32_t second_address,
					    uint32_t length, bool *equal)
{
	uint8_t first_chunk[COMPARE_CHUNK_SIZE];
	uint8_t second_chunk[COMPARE_CHUNK_SIZE];

	*equal = false;

	for (uint32_t offset = 0; offset < length; offset += COMPARE_CHUNK_SIZE) {
		uint32_t chunk_length = min_u32(length - offset, COMPARE_CHUNK_SIZE);

		TRY(flash_read(journal, first_address + offset, first_chunk, chunk_length));
		TRY(flash_read(journal, second_address + offset, second_chunk, chunk_length));

		if (memcmp(first_chunk, second_chunk, chunk_length) != 0) {
			return CL_JOURNAL_OK;
		}
	}

	*equal = true;
	return CL_JOURNAL_OK;
}
```

It's about twice as long. In return, no line has to be read twice, and every name says what it is.
