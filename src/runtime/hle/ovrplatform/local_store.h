#pragma once
#include <filesystem>

#include "hle/ovrplatform/provider.h"

namespace venture::ovrplatform {
class Session;
// Registers the local Quest store handlers for entitlement and IAP. The viewer
// always owns the running app; every SKU named by the game is granted, listed
// as a purchase, and can be consumed. Meta sign-in, /me, User Proof nonces and
// all other Platform services keep going through the session's Provider.
void register_local_store_handlers(Session&, const AppIdentity&);
// Grants the add-on SKUs a game's plan.json catalog declares, so titles that
// ask GetViewerPurchases before naming their SKUs see the catalog from launch.
void seed_local_store_from_plan(Session&, const std::filesystem::path& plan_path);
}  // namespace venture::ovrplatform
