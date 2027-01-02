#pragma once

// Claim a writable relay page during guest bootstrap, before the rest of the
// hosted runtime maps its dependencies. Hook installation still happens later.
void DobbyReserveLibcRelayPage();

// Targets must be readable. Preserve BTI, then hook a live AArch64 entry using
// one aligned B instruction. Refuse Dobby's multi-instruction fallback: another
// thread may already be inside the function. Far replacements use owned relay
// pages retained until process exit; installation is serialized, calls are not.
int DobbyHookSingleInstruction(void *address, void *replacement, void **original);

// Restore the entry after callers have quiesced. This does not make Dobby's
// relocated-original teardown safe while another thread is executing it.
int DobbyDestroySingleInstruction(void *address);
