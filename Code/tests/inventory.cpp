#include <TiltedCore/Stl.hpp>
#include <TiltedCore/Buffer.hpp>
#include <optional>
#include <Structs/Inventory.h>
#include <catch2/catch.hpp>

TEST_CASE("Inventory matches crafted enchantments across clients", "[inventory][enchantment]")
{
    Inventory::Entry ring{};
    ring.BaseId = {0, 100};
    ring.Count = 1;
    ring.ExtraEnchantId = {0xFFFFFFFF, 123};
    ring.EnchantData.Effects.push_back({10.f, 0, 20, 1.f, {0, 42}});

    Inventory::Entry other = ring;
    other.ExtraEnchantId.BaseId = 987;

    SECTION("Removing a recreated ring leaves the plain and differently enchanted rings intact")
    {
        Inventory::Entry plain{};
        plain.BaseId = ring.BaseId;
        plain.Count = 1;
        Inventory::Entry stronger = ring;
        stronger.EnchantData.Effects[0].Magnitude = 20.f;

        Inventory inventory{};
        inventory.AddOrRemoveEntry(plain);
        inventory.AddOrRemoveEntry(stronger);
        inventory.AddOrRemoveEntry(ring);
        REQUIRE(inventory.Entries.size() == 3);

        other.Count = -1;
        inventory.AddOrRemoveEntry(other);
        REQUIRE(inventory.Entries.size() == 2);
        CHECK(inventory.Entries[0] == plain);
        CHECK(inventory.Entries[1] == stronger);
    }

    SECTION("Partial and final withdrawals use the same stack")
    {
        Inventory inventory{};
        ring.Count = 2;
        inventory.AddOrRemoveEntry(ring);
        other.Count = -1;
        inventory.AddOrRemoveEntry(other);
        REQUIRE(inventory.Entries.size() == 1);
        CHECK(inventory.Entries[0].Count == 1);
        inventory.AddOrRemoveEntry(other);
        CHECK(inventory.Entries.empty());
    }

    SECTION("Charge, enchantment type and every effect still distinguish stacks")
    {
        REQUIRE(ring.CanBeMerged(other));
        other.ExtraEnchantCharge = 10;
        CHECK_FALSE(ring.CanBeMerged(other));
        other = ring;
        other.EnchantData.IsWeapon = true;
        CHECK_FALSE(ring.CanBeMerged(other));
        other = ring;
        other.EnchantData.Effects.push_back({5.f, 0, 0, 2.f, {0, 43}});
        CHECK_FALSE(ring.CanBeMerged(other));
    }

    SECTION("Permanent enchantments still match by form ID")
    {
        other.ExtraEnchantId.ModId = 1;
        CHECK_FALSE(ring.CanBeMerged(other));
        ring.ExtraEnchantId.ModId = 1;
        CHECK_FALSE(ring.CanBeMerged(other));
        other.ExtraEnchantId = ring.ExtraEnchantId;
        CHECK(ring.CanBeMerged(other));
    }

    SECTION("Missing effects cannot make unrelated temporary IDs match")
    {
        other.EnchantData.Effects.clear();
        CHECK_FALSE(ring.CanBeMerged(other));
        ring.EnchantData.Effects.clear();
        CHECK_FALSE(ring.CanBeMerged(other));
        CHECK(ring.CanBeMerged(ring));
    }
}
