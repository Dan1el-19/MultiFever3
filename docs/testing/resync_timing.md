# Resync stage timings

Purpose: find out which stage dominates the duration of a full-save resync (observed: about 26 s for an 18.9 MB save, stage split unknown). Since this change every resync writes stage durations to `bridge.log` on both sides. No wire change, no config flag: the lines are always written.

## Log lines

Host (one `SUMMARY` line per completed resync, next to `host resync COMPLETED`):

```
sync: host resync SUMMARY tid=N total_ms= capture_ms= transfer_ms= await_ready_ms= host_load_ms=
  read_ms= sha_ms= compress_ms= polls= chunks= bytes= compressed= send_Bps= polls_per_s= ready=
```

Client (next to `client resync COMPLETED`):

```
sync: client resync SUMMARY tid=N total_ms= receive_ms= load_ms= wait_start_ms=
  decompress_ms= sha_ms= write_ms= chunks= bytes= compressed= recv_Bps=
```

Both lines carry the same `tid`. Provider lines with the game-side split:

| Line | Fields |
| :--- | :--- |
| host `resync provider: save reported ok by Lua` | `game_save_ms` (save requested -> Lua reported the save written) |
| host `resync provider: hash done` | `ms` (SHA-256 of the captured file; part of `capture_ms`) |
| host `resync provider: host load reported ok by Lua` | `game_load_ms` (host world reload) |
| host `resync provider: host verify hash done` | `ms` (verification hash; part of `host_load_ms`) |
| client `resync provider: client load done` | `prepare_ms` (flush, hash check, rename), `game_load_ms` (world reload), `verify_hash_ms`, `since_begin_ms` |

## Stages

Host. Without retries the stages are contiguous and add up: `total_ms = capture_ms + transfer_ms + await_ready_ms + host_load_ms`. With a retry, `total_ms` also covers the failed attempt and the retry delay.

| Field | Covers |
| :--- | :--- |
| `capture_ms` | start of the attempt until the save is captured and hashed (game save plus hashing) |
| `transfer_ms` | `RESYNC_START` sent until the last client stream is finished (read, compress, send) |
| `await_ready_ms` | last `RESYNC_END` sent until every client reported `RESYNC_READY` (client load) |
| `host_load_ms` | the host loads the captured save into its own game |
| `read_ms`, `sha_ms`, `compress_ms` | time spent inside the file read, SHA-256 and zstd calls during the transfer, summed over client streams (on the pump thread; compare with `transfer_ms`) |
| `polls`, `chunks`, `polls_per_s` | number of `pump_resync` calls and `RESYNC_CHUNK` messages in the transfer; the transfer is bounded by `resync_max_chunks_per_poll` (16) times the chunk size (128 KiB) per poll, so a low `polls_per_s` limits the throughput |
| `send_Bps` | compressed bytes per second over `transfer_ms` |

Client: `total_ms = receive_ms + load_ms + wait_start_ms`, counted from `RESYNC_START`. `receive_ms` is network receive plus decompress, hash and write (`decompress_ms`, `sha_ms`, `write_ms` are the CPU shares); `load_ms` is the world reload with verification; `wait_start_ms` is the wait for the host (other clients, host load) until `SESSION_START`. The time before `RESYNC_START` (host capture) is not part of the client total; it is the host's `capture_ms`.

## How to read the result

1. Largest of `capture_ms`, `transfer_ms`, `await_ready_ms`, `host_load_ms` is the bottleneck stage.
2. `transfer_ms` large with small `read_ms + sha_ms + compress_ms`: the transfer is limited by polling or the network. Check `polls_per_s` (needs at least 20 Hz) and compare `send_Bps` with the link.
3. `transfer_ms` large with `compress_ms` close to it: compression level (`resync_compression_level`) is the lever.
4. `await_ready_ms` is about the client's `receive_ms` tail plus its `load_ms`: the client world reload dominates; split by `game_load_ms` vs `verify_hash_ms`.
5. `capture_ms` large: split by `game_save_ms` and the hash `ms`.

## In-game check

Part of the batched in-game session (task 6 in `PROGRESS.md`). Use any existing resync scenario (`B_resync`, `B_desync`, manual `resync.trigger`) on a build that contains this change. After the resync, copy both `bridge.log` files and extract the lines with `resync SUMMARY` and `resync provider:`. Record the numbers in the result document of that session. Expected: both SUMMARY lines present with the same `tid`, the stage sums consistent with `total_ms`, no change in the result of the scenario. Repeat once on a large save (acceptance criterion 3 in `PROGRESS.md` section 5) to see how the stages scale.
