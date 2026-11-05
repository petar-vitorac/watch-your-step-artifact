# Core co-location

§4.3 and §5.4. Enclave with a thread pair that runs the HyperRace-style
co-location test in the atomic stub and checks the sibling's SSA marker.

Needs the SDK with `0003-hyperspace-check.patch`.

```
make
./app demo  [cpu0 cpu1]                          # show the test and sibling monitoring
./app micro [cpu0 cpu1] [n]                      # cost per resumption (§5.4)
./app macro [cpu0 cpu1] [chains] [steps] [reps]  # end-to-end workload (§5.4)
```

`cpu0`/`cpu1` must be the two logical CPUs of one physical core.
