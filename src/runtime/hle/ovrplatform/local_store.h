#pragma once
#include "hle/ovrplatform/provider.h"

namespace venture::ovrplatform {
class Session;
// Registers the local Quest store handlers for entitlement and IAP. The viewer
// always owns the running app; every SKU named by the game is granted, listed
// as a purchase, and can be consumed. Meta sign-in, /me, User Proof nonces and
// all other Platform services keep going through the session's Provider.
void register_local_store_handlers(Session&, const AppIdentity&);
}  // namespace venture::ovrplatform
