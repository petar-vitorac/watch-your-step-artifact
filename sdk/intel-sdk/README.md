# Patched Intel SGX SDK

Patches on top of Intel SGX SDK 2.23, which the paper's experiments use (§5).
Clone it here first:

```
git clone -b sgx_2.23 https://github.com/intel/linux-sgx.git
# commit 242644c77764fe46da2f86f352f4fdca349f2926
```

| Patch | What |
|---|---|
| `0000-32bit-compatibility-fixes.patch` | 32-bit build fixes (only with `M32=1`) |
| `0001-reconfigure-AEP-TCS-ebase.patch` | SGX-Step hooks for AEP/TCS, needed by `app/ctd-zero` |
| `0002-enforce-cache-enabled.patch` | Cache activation check in the atomic stub (§4.2) |
| `0003-hyperspace-check.patch` | Co-location test in the atomic stub (§4.3) |
| `0004-random-delay-levels.patch` | Random delay policies (§3.2) |

`patch_sdk.sh` applies 0000 (if `M32` is set) and 0001. Apply the mitigation
you want to test (0002, 0003 or 0004) on top with `patch -p1` inside
`linux-sgx`, then run `install_SGX_SDK.sh` to build and install the SDK and PSW.
