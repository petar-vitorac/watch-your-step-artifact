# watch-your-step-artifact

Artifact for *Watch Your Step: Hardening Interrupt-Aware SGX Enclaves Against Advanced Single Stepping Attacks*.

- `sdk/intel-sdk`: SDK patches (§3.2, §4.2, §4.3)
- `app/ctd-zero`: CTD zero-step oracle PoC (§3.1, §5.1)
- `app/ctd-fix`: CTD fix (§3.1)
- `app/cache-check`, `app/cache-check-enclave`: cache check (§4.2, §5.3)
- `app/hyperspace-check`: core co-location (§4.3, §5.4)
- `utility`: disable caches on a core (§5.3)
