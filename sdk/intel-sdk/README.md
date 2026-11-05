# Patched Intel SGX SDK

Clone the SDK here at tag `sgx_2.23` (commit `242644c77764fe46da2f86f352f4fdca349f2926`):

```
git clone -b sgx_2.23 https://github.com/intel/linux-sgx.git
```

Patches 0000 and 0001 come from SGX-Step and are applied by `patch_sdk.sh`; they are not part of the paper.
On top, apply one of the paper's patches with `patch -p1` in `linux-sgx`:

- `0002-enforce-cache-enabled.patch`: cache activation check (§4.2)
- `0003-hyperspace-check.patch`: co-location test (§4.3)
- `0004-random-delay-levels.patch`: random delay policies (§3.2)

Then run `install_SGX_SDK.sh`.
