# Cache check (user space)

§5.3. Runs the cache check outside an enclave to measure false positives/negatives.

```
make && taskset -c <cpu> ./cache_check [n] > out.csv
```
