#pragma once

struct BGSAction;

struct DefaultObjectManager
{
    static DefaultObjectManager& Get();

    uint8_t padB8[0xB8];
    TESForm* leftEquipSlot;
    TESForm* rightEquipSlot; // also ammo slot?
    TESForm* eitherEquipSlot;
    TESForm* voiceEquipSlot;
    TESForm* potionEquipSlot;
    uint8_t pad0[0x220 - 0xE0];
    BGSAction* someAction; // 220, ActionIdle (objects[64])
    uint8_t pad228[0x310 - 0x228];
    BGSAction* actionDeath;     // 310, objects[94]
    BGSAction* actionDeathWait; // 318, objects[95]
    uint8_t pad320[0x390 - 0x320];
    BGSAction* actionRagdollInstant; // 390, objects[110]
    uint8_t pad398[0xBC0 - 0x398];
    bool isSomeActionReady; // BC0
};

static_assert(offsetof(DefaultObjectManager, leftEquipSlot) == 0xB8);
static_assert(offsetof(DefaultObjectManager, rightEquipSlot) == 0xC0);
static_assert(offsetof(DefaultObjectManager, potionEquipSlot) == 0xD8);
static_assert(offsetof(DefaultObjectManager, someAction) == 0x220);
static_assert(offsetof(DefaultObjectManager, actionDeath) == 0x310);
static_assert(offsetof(DefaultObjectManager, actionDeathWait) == 0x318);
static_assert(offsetof(DefaultObjectManager, actionRagdollInstant) == 0x390);
static_assert(offsetof(DefaultObjectManager, isSomeActionReady) == 0xBC0);
