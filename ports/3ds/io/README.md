# The 3DS's sound and network

Phase 4 of the port, built and tested apart from the game (2026-12-23). Both tests pass in Azahar; nothing here has run on a console yet.

## How the game gets it

`ports/3ds/CMakeLists.txt` makes the target `falcon_3ds_game` and then does `include(io/io.cmake)`. That adds everything to it:

| Here | In place of the Wii's |
|---|---|
| `shim/miniaudio.h` | `shim/miniaudio.h` (`src/audio/miniaudio_impl.cpp` builds it) |
| `net_3ds.cpp`: sockets, names, SRV records, `TlsStream`, dialogs | `net_wii.cpp` |
| `crypto_3ds.cpp`: `randomBytes`, `sha256`, `rsaSign`, `Cfb8` | `crypto_wii.cpp` |
| `mbedtls_3ds_config.h` | `mbedtls_wii_config.h`, which it includes, with mbedTLS's locks on |
| `shim/sys/socket.h`, `shim/netinet/in.h` | names libctru lacks: `SO_RCVTIMEO`, `SO_SNDTIMEO`, `SO_KEEPALIVE`, `in6_addr` |

What the game has to bring:

* `ports/3ds/thread_exit.cpp`, and `ports/3ds/heaps.cpp` with a `kFalconLinearHeap` (the sound takes 12 KB of linear memory).
* `FALCON_CONSOLE` in `src/net/crypto.cpp`, `src/platform/tls_http.cpp` and `src/net/server_pinger.cpp` (the PC's own code left out; `wiiLookupSrv` called).
  The pinger's other `GEKKO` parts (the flag 4, asking `connect` again) must stay the Wii's alone: the 3DS takes the PC's way there.
* Threads that use HTTPS need more than libctru's 32 KB of stack is comfortable for: a request used 18 KB before the caller's own. The tests give 64.
* `src/net/connection.cpp` lifts its reader's priority on the Wii only (`__wii__`). On core 0 the 3DS needs the same, or a busy worker there delays keep-alives.
* mbedTLS 3.6.8's source: `-DFALCON_MBEDTLS_DIR=<the main folder>/build-wii/third_party/mbedtls-3.6.8` from a worktree.

The trusted certificates are taken out of `ports/wii/net_wii.cpp` by `io.cmake`: one list for both consoles.

## How it works

* **Sound:** one stereo channel at 48 kHz, three blocks of 1024 frames, mixed by a thread on core 0 (priority 0x28: above the main thread's 0x30).
  Without `sdmc:/3ds/dspfirm.cdc` no device opens; the engine says so in the log and the game is silent. libctru stops the DSP in the HOME Menu and in
  sleep, and the mixing waits with it. If the DSP comes back without its queue, the thread starts it again after 0.3 s.
* **Sockets:** libctru sends every thread's calls through one session of the `soc:u` service, so a `recv` that waits inside it could hold up every other
  thread's `send` (not proved on a console; Azahar does not show it). All sockets are therefore non-blocking and the waiting is done in the program, by
  wrapping `socket`, `connect`, `recv`, `send`, `poll`, `fcntl` and `setsockopt` at the link. The sources see ordinary blocking sockets.
* **Names:** the console's look-up first, then a DNS server asked directly (the console's own two, then 1.1.1.1 and 8.8.8.8). SRV records always that way.
  `FALCON_TEST_DNS=<address>:<port>` asks only that one.
* **Randomness:** `PS_GenerateRandomBytes`, else `sslcGenerateRandomData`, into mbedTLS's generator. With neither there is no secure connection.
* **The clock** is the owner's local time, taken for UTC, as nothing tells the time zone. A certificate made in the last few hours can be refused as "in the
  future"; the log gives the reason and the date.

## Tests

    node ports/3ds/io/test/run.mjs [audio_test|net_test] [--main <the main folder, from a worktree>]

It builds both, and runs them in a copy of Azahar in `build/3ds-io`, silent, with its own card. All its servers listen on 127.0.0.1 only: TLS with good and
bad certificates (made anew for each run), DNS, a cipher echo, a status answer and `tools/fake_server`. `audio_test` copies two of the player's own
sounds to the test card; nothing of the game goes into the programs or the repository. The `dspfirm.cdc` it puts there is 1 KB of zeros: Azahar plays the
DSP's part itself.
