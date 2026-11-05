    ## Issue 3: CTD `*RIP` dereference acts as a "zero-step oracle"

When interrupting the atomic mitigation code itself, a nested context will be built and the CTD will be ran with the RIP pointing in the mitigation. Only later (during the atomic mitigation stub), will it be detected that the mitigation needs to be rolled back and the old CTD result used.

One of the explicit design objectives of the mitigation, as described in the AEX-Notify academic paper linked above, is to "prevent the adversary from detecting whether or how much instruction-granular, intra-page forward progress
has been made after each enclave re-entry".

### CTD implementation bug

The CTD currently unconditionally accesses `*SSA[0].RIP` and, thus, directly leaks the page offset of the previously interrupted instruction pointer, _including for nested contexts._

### Vulnerability impact

This should allow to _deterministically_ detect zero steps: simply observe (e.g., with SGX-Step + A/D bits as the CTD runs _without_ AEX-Notify enabled and is, thus, still single-steppable) whether the `*RIP` access in the CTD accesses the mitigation vs. application page. In principle this should allow to fully bypass the entire single-stepping defense by conservatively underestimating the timer interval and filtering out abundant zero-steps. This is highly similar to the randomization bypass originally described in the AEX-Notify paper (linked above):

> adversaries may conservatively underestimate the random padding delay and rely on page-table A-bits to filter out the abounding zero-step observations, resulting in a substantially slower, yet accurate single-stepping primitive. Randomization, therefore, may reduce the accuracy of SGX-Step per interrupt, but it does not achieve G1 . For example, Figure 5 (right) illustrates how adversaries may arm the APIC timer and choose a number n of NOP instructions before resuming the enclave, such that the distribution Y for APIC interrupt arrival has an arbitrarily small overlap m with the the randomized latency distribution X of a modified ERESUME instruction (i.e., most interrupts will zero-step and only very few single-step interrupts arrive just after ERESUME completion).

### Proof-of-concept exploit

`ctd-zero` contains a PoC that uses page faults to reliably reproduce AEXs (but timer interrupts could also be used instead).
We first trigger an AEX using a memory read on a target page with no access permissions (`PROT_NONE`), and keep `PROT_NONE` or allow read access to the target page to simulate either a zero-step or a single-step, respectively. On the next AEX the attacker can determine if the previous AEX occurred was a zero-step or a single-step by observing if the dereferencing of `RIP` in the CTD (`ct_decode`) accesses a mitigation or application code page.

Note that, although this proof-of-concept relies on page faults (to ease reproduction and avoid external dependencies on SGX-Step), an attacker that sends timer interrupts and observes PTE A/D bits can observe the exact same information. Either way the attacker can differentiate between between zero-stepping and single-stepping, thus defeating the explicit mitigation purpose.

### Mitigation

The mitigation should decide in constant-time _before_ calling the CTD that the previous interrupt was in the mitigation, and, if so, call the CTD with the previously stored RIP (akin to the existing constant-time check that decides to roll-back the mitigation and use the old CTD result). This would ensure that the observed CTD accesses are identical for repeated mitigation zero-steps.

We included a minimal patch `ctd_cselect_mitigation_rip.patch` that does exactly this, using a carefully written assembly helper function, and we experimentally validated that this patch thwarts our PoC attack.
