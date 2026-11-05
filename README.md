# watch-your-step-artifact

Artifact for the paper *Watch Your Step: Hardening Interrupt-Aware SGX Enclaves Against Advanced Single Stepping Attacks*.

| Folder | Paper section |
|---|---|
| `sdk/intel-sdk` | SDK patches for all mitigations (§3.2, §4.2, §4.3) |
| `app/ctd-zero` | CTD zero-step oracle PoC (§3.1, §5.1) |
| `app/ctd-fix` | CTD patches (§3.1) |
| `app/cache-check`, `app/cache-check-enclave` | Cache activation check (§4.2, §5.3) |
| `app/hyperspace-check` | Core co-location (§4.3, §5.4) |
| `utility` | Kernel module/helpers to disable caches (§5.3) |

Start with `sdk/intel-sdk` to build the patched SDK.
