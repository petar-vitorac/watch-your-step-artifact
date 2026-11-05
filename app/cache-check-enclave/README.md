# Cache check (enclave)

§4.2. End-to-end test of the cache activation check in the atomic stub. The
enclave spins and counts progress and AEXs while the app turns caching on, off
and on again on the enclave's core. With caches off, progress stops and the AEX
count keeps growing (the check fails with `ud2` and the stub restarts).

Needs the SDK with `0002-enforce-cache-enabled.patch` and the
`utility/cache-control-kernel` module loaded.

```
make
sudo ./app [cpu] [seconds per phase]
```
