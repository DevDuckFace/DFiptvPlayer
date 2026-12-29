# dfiptv-tinyasr

A small Windows program that recognizes speech and detects the spoken language with
[TinyASR](https://github.com/dkaraush/tinyasr), on the CPU. Another program starts it and talks to it through its
standard input and output. It opens no window and no network connection, and writes nothing to disk.

DFiptvPlayer uses it for live captions when TinyASR is chosen. DFiptvPlayer is a separate program under the MIT
license: the two share no code, only the protocol below.

## License

GPL-3.0-or-later, see `LICENSE`. `tinyasr/` is an unmodified copy of TinyASR (`src`, `include`, `Cargo.toml`,
`Cargo.lock`, `LICENSE`) at commit `8bdecc4d2bdd3eb53f3c7961372f8b102ea86dd0`; `src/main.cpp` is ours, under the same
license. The models are not included.

## Build

Needs Visual Studio 2022 Build Tools (C++) and Rust 1.101 or newer for `x86_64-pc-windows-msvc`.

    build.bat [folder of the Rust toolchain]

Without the folder, `cargo` and `rustc` come from `PATH`. The result is `out\dfiptv-tinyasr.exe` and
`out\dfiptv-tinyasr-1.zip`, with the program, `LICENSE` and `SOURCE.txt`. TinyASR has no dependencies, so the build
downloads nothing.

## Run

    dfiptv-tinyasr.exe <silero_vad.onnx> <tinylid.bin> <threads per recognizer>

Paths are UTF-8, and the models are the uncompressed files. The program ends when its standard input closes.

## Protocol, version 1

Both directions carry frames: `u32 type`, `u32 size`, then `size` bytes. Numbers are little-endian; `text` is a `u32`
length followed by UTF-8 bytes; audio is mono 32-bit float at 16 kHz, in [-1, 1], up to the end of the frame.

To the program:

| type | name | content |
| --- | --- | --- |
| 1 | open | `u32 stream`, `text language`, `text path of the .tzf pack`. Ends the previous stream; its unread audio is dropped |
| 2 | audio | samples of the open stream, any amount |
| 3 | close | nothing. Ends the stream |
| 4 | detect | `u32 id`, samples (the first 30 s of speech count). Replaces a request still waiting |

From the program:

| type | name | content |
| --- | --- | --- |
| 100 | ready | `u32 protocol version`. Always first |
| 101 | events | `u32 stream`, `u64 samples heard so far`, `text` with a JSON list of the events in `tinyasr/include/tinyasr.h`. One for each 160 ms of audio |
| 102 | language | `u32 id`, `u32 milliseconds of speech found`, `u32 count`, then `f32 probability` and `text code` for each, best first (up to 5; none if there was under half a second of speech) |
| 103 | error | `u32 stream` or `id` (0: the program could not start), `text` |

Recognition and detection run on separate threads, so answers of one do not wait for the other.
