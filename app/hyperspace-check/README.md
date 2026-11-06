# Core co-location

§4.3, §5.4. Needs patch 0003. `cpu0`/`cpu1` must be siblings on one core.

```
make
./app demo  [cpu0 cpu1] [pad0 pad1 [threshold]]
./app micro [cpu0 cpu1] [n]                      # cost per resumption
./app macro [cpu0 cpu1] [chains] [steps] [reps]  # end-to-end workload
```
