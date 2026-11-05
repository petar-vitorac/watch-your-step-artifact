# Cache check (user space)

§5.3. Runs the instruction sequence of the cache activation check (§4.2,
`0002-enforce-cache-enabled.patch`) outside an enclave, to measure false
positives/negatives and calibrate `CT_CACHE_MIN`/`CT_CACHE_RATIO`.

```
make
taskset -c <cpu> ./cache_check [n] > out.csv   # columns: miss,hit,pass
```

Run once with caches enabled and once disabled on `<cpu>` (see `utility`).
