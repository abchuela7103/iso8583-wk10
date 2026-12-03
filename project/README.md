# Week 10, Day 3 — ISO 8583 Parser (C++17)

This repository begins with the **completed Day 2 TCP gateway**. Its networking
code is provided so that you can concentrate on the ISO 8583 message parser.

## What you receive

- `include/iso8583_parser.hpp`: the complete public class interface and its contracts.
- `src/iso8583_parser.cpp`: function bodies with numbered `TODO` markers.
- `include/{session,gateway,logger}.hpp` and corresponding `.cpp` files:
  the working Day 2 reference gateway.
- `CMakeLists.txt`: builds the gateway and the standalone parser library.
- `tests/parser_tests.cpp`: public tests for the parser.
- `Day_03_Student_Worksheet.md`: assignment and five secure-coding questions.

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The starter **compiles**, but the parser tests intentionally fail until the
`TODO` implementations are complete.

## Important boundaries

1. The parser receives an entire ISO **payload**. Do not include the two-byte
   TCP length header in `Iso8583Parser::parse()`.
2. Use the NIBSS POS Interface v1.16 specification supplied in the lab.
   Never assume that another ISO 8583 profile has identical field formats.
   The [official NIBSS specification](https://nibss-plc.com.ng/wp-content/uploads/2023/03/pos-interface-specification-ver-1-161.pdf)
   is also available online.
3. The bitmap in this exercise uses 16 ASCII hexadecimal characters per
   64-bit bitmap. Support primary and secondary bitmaps.
4. Only decode fields. No Luhn checks, authorization logic, SQL, or response
   generation is required today.
5. Do not silently accept truncated data, unknown fields or leftover bytes.
   Throw `ParseError` and do not return partial results.
6. The Day 2 gateway continues forwarding bytes unchanged. The parser is a
   separate component; do not modify transaction contents while parsing.

Keep the given class and function signatures. Automated grading calls them
directly, so replacing the interface will make otherwise working code harder
to grade.
## Coding Questions
1. Calling substr(offset, 6) when only five bytes remain is unsafe because the read goes past the end of the available payload. Depending on the implementation and buffer state, this can either throw an unexpected out-of-bounds exception or silently read fewer/unintended bytes from the wire instead of rejecting a truncated message, breaking downstream field alignment.


2. Integer overflow in if (offset + length > wire.size())
Because offset and length use an unsigned type (std::size_t), adding them can wrap around past SIZE_MAX to a small number. If offset is near or past the end and length is crafted near SIZE_MAX, offset + length can wrap around to a small value that fails > wire.size(), letting an out-of-bounds read or write slip through.

An equivalent overflow-safe check validates offset first and compares against the remaining capacity using subtraction

3. Copying 24 bytes into a 16-byte stack buffer causes a stack buffer overflow by writing 8 bytes past the end of the array. Overwriting adjacent stack memory can corrupt local variables, saved frame pointers, or the function's saved return address. Where stack protections are absent or bypassed, an attacker can overwrite the return address with a chosen address and redirect execution to arbitrary code.


4. std::vector<char> buffer(32) and std::memcpy(buffer.data(), input, declared_length)
This creates a heap buffer overflow risk because declared_length comes from untrusted wire data. An attacker can send a declared_length larger than 32, causing std::memcpy to write past buffer's heap allocation and corrupt adjacent heap metadata or objects, or set a length larger than the remaining bytes in input.

Before calling std::memcpy, verify both:

declared_length <= buffer.size() (so it fits inside the 32-byte buffer).

declared_length <= available_input_bytes (so it does not read past the end of input).

5. Format-string injection in std::printf(received_text) vs std::printf("%s", received_text)
Passing received_text directly as the format string lets an attacker embed format specifiers (such as %x, %s, or %n) inside the logged field. Attackers can use specifiers like %x or %s to leak stack/memory contents, or %n to write arbitrary values to memory addresses referenced by format arguments.

Using std::printf("%s", received_text) is safer because the format string is a fixed literal ("%s"), treating received_text as data.