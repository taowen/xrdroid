#include <doctest/doctest.h>
#include "launcher/platform/android/platform_binding.h"

TEST_CASE("Android store credentials remain bound to the launch record") {
  using venture::launcher::headset::matches_platform_app;
  venture::android::HeadsetGame game{"test.example", "1234", "5678", 1, "1", "account"};
  CHECK(matches_platform_app(game, {{"op", "identity"}}));
  CHECK(matches_platform_app(game, {{"op", "entitlement"}}));
  CHECK(matches_platform_app(game, {{"op", "credentials"}, {"appId", "1234"}}));
  CHECK_FALSE(matches_platform_app(game, {{"op", "credentials"}}));
  CHECK_FALSE(matches_platform_app(game, {{"op", "credentials"}, {"appId", nullptr}}));
  CHECK_FALSE(matches_platform_app(game, {{"op", "credentials"}, {"appId", "5678"}}));
  CHECK_FALSE(matches_platform_app(game, {{"op", "refresh"}, {"appId", "5678"}}));
  game.app_id.clear();
  CHECK_FALSE(matches_platform_app(game, {{"op", "identity"}}));
  game.binary_id.clear();
  CHECK(matches_platform_app(game, {{"op", "credentials"}, {"appId", "1234"}}));
}
