# Utilities

Used to disable caches on a core for the cache check experiments (§5.3).

- `cache-control-kernel`: kernel module exposing `/dev/cache_control`; ioctl
  `0` disables caching (`CR0.CD`, MTRRs) on `target_cpu` (default 10), `1`
  restores it. Build with `make`, load with `insmod disable_cache.ko`.
- `disable-cache-now`: `disable.c`/`enable.c` call that ioctl from the shell.
