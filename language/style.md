# CardLang coding rules

**Status: agreed on 2026-12-05.** `tests/card_style.py` checks them. The applets are converted step by step: those that don't follow the rules yet are in a list there.

They apply to the CardLang code of this repository's applets, in `examples/`. Tests that exist to exercise the language, the conformance corpus and `tests/testdata/`, aren't covered: their odd shapes are the point.

**The aim:** someone who knows the protocol an applet implements, but not the applet, can read a function from top to bottom once and say what it does, what it answers, and how it fails. When a rule gets in the way of that, the aim wins.

**The numbers below are guidelines, not walls.** A function can go over one for a good reason, and a comment then says what it is (AS-30).

## 1. Simple

**AS-1 One job.** A function does one thing, and its name says it. If the name needs an "and", there are two functions.

**AS-2 Short.** Aim for a body of at most 40 lines; most should have fewer than 25. A command handler that reads its request, does one thing and answers is the model.

**AS-3 Flat.** Blocks nest at most two deep inside a function: an `if` in a loop, for example. Deeper code wants a function of its own.

**AS-4 Failures first.** Check what can be wrong with `require`, and go on with the normal path unindented. A `require` says the rule it enforces, through its error's name.

**AS-5 Few things to remember.** At most 5 parameters and 8 locals. Values that travel together become a struct, such as a `Span` for an offset and a length.

**AS-6 Simple conditions.** A condition has at most three parts. A longer one becomes a function returning `bool`, or a `var` with a name.

**AS-7 One topic per file.** A file covers one topic (the PIN, the keys, CBOR) and has at most about 250 lines. Its first lines say what the topic is, and which specification it follows.

## 2. Layout

**AS-8 Four spaces** of indentation, no tabs. A wrapped line is indented four more than the line it continues.

**AS-9 Lines of at most 100 columns.** A call that doesn't fit has one argument per line; a struct literal that doesn't fit has one field per line, each ending with a comma.

**AS-10 One statement per line,** and one variable per `var`.

**AS-11 Blank lines** separate functions, and the groups of declarations at the top of a file. Inside a function, a blank line separates steps; two in a row never appear.

**AS-12 Spaces** around binary operators and after commas; none inside brackets or before a colon. `a[i..i + 4]`, `KeySpec { type: KeyType.Aes256 }`.

**AS-13 The order of a file:** its comment, then constants, types and session or persistent state, then functions, callers before the functions they call, so a file reads from the top.

## 3. Names

**AS-14 Case.** Functions, parameters and locals in `snake_case`; constants in `UPPER_SNAKE_CASE`; types, enums and their variants in `PascalCase`.

**AS-15 Whole words.** A name is made of words or of the specification's own terms: `pin_retries`, `pinUvAuthParam` as `pin_uv_auth_param`, `cose_key`. No single letters, except an index `i` in a loop of a few lines, and a specification's own one-letter names (`x` and `y` of a point, `z` of ECDH) when a comment says where they come from.

**AS-16 Says what it holds.** `offset` and `length`, not `at` and `n`; `signature_length`, not `len2`. A count of bytes ends in `_length` or `_size`, consistently within a file.

**AS-17 Functions are verbs or questions:** `read_protocol`, `derive_shared_secret`, `is_locked`.

## 4. Numbers

**AS-18 No bare numbers** except 0 and 1. A size, an offset, a tag, an instruction or a status word has a constant with a name. The name says what it is in the protocol: `CTAP_MAKE_CREDENTIAL`, `TAG_KEY_REFERENCE`, `P256_POINT_SIZE`.

**AS-19 Sizes come from the data where they can.** `point.length` rather than `65` again; a slice's end is its start plus a named size.

**AS-20 Byte layouts have named offsets.** A message laid out by hand gets a constant for each field's offset, or a comment above it that draws the layout.

**AS-21 Constants live with their topic,** or in `constants.card` when several files share them. A constant used once and explained by its name may stay next to its use.

## 5. Outcomes and errors

**AS-22 Every error has a name** in the applet's `errors` set, and its name says what was wrong for the caller, not where it happened.

**AS-23 `attempt` reads as a step.** One `attempt` per statement. The language can't yet drop a payload in one statement, so a result that isn't needed is still stored, in a variable named for what it is (`written`, `signature_length`), never `n`.

**AS-24 `ignore` says why.** A comment above it says why the outcome doesn't matter.

**AS-25 Transactions are short,** and contain only what must commit together. A comment says what that is.

## 6. Comments

**AS-26 Every function has a comment above it** that says what it does, what it answers, and the section of the specification it implements.

**AS-27 Comments say why,** or what the specification requires; they don't repeat the code. They are full sentences, and start with a capital letter.

**AS-28 Comments stand above the code** they describe, not beside it, except a short note on a constant's value or a struct's field.

**AS-29 No banners,** no commented-out code, and no `TODO` without a plan that names it.

## 7. Exceptions

**AS-30 An exception is rare and visible.** The comment above the code says which rule it breaks and why, starting with the rule's number: `// AS-2: the steps of makeCredential only make sense together.`

## 8. Not settled here

- **Dropping a payload.** A call whose result isn't needed has to be stored (AS-23) or matched with `Ok(_)`. A short form for dropping a payload is a question for the language, not for these rules.
- **A formatter.** Nothing lays CardLang code out yet. Section 2 is checked, and fixed by hand. A formatter in `clc` would make the layout free to follow, and the check would then compare with it.

## 9. How it's checked

A check of its own, a row of the quick run, would read every applet with the compiler's front end and report:

| Rule | What the check sees |
|---|---|
| AS-2, AS-3, AS-5, AS-6 | The length, nesting, parameters and locals of each function, and the parts of each condition |
| AS-7 | The length of each file, and its first comment |
| AS-8 to AS-12 | The layout, line by line |
| AS-14, AS-15 | The case and length of every name, with a list of the specifications' short names |
| AS-18 | Every number literal outside a constant's declaration |
| AS-26, AS-28, AS-29 | A comment above each function, comments beside code, banners |
| AS-30 | That an exception names a rule |

The rest is left to the reader.
