#pragma once

/**
 * @brief Client-only fixes for the Precision mod's melee hits on synced actors.
 *
 * Precision replaces the game's melee hit detection with contacts of an attack collider on the weapon against a clone
 * of the target's skeleton. It drops a contact when the weapon's point velocity is zero and the hand's bone has none
 * either, which happened on most swings at another client's actors although the weapon was inside their body. It also
 * gives an actor whose character controller is jumping or in the air iframes on everything below the upper spine, and
 * a remote actor's controller keeps that state because its movement update doesn't run (see HookActorProcess).
 *
 * Through Precision's contact listener callback, which runs right before those checks, a still weapon of a local
 * attacker gets a small velocity towards the target, and a remote target's controller is put back on the ground. Does
 * nothing when Precision isn't loaded.
 */
namespace PrecisionCompatibility
{
// Finds Precision and registers the contact callback once. Called every frame, cheap after the first call.
void Update() noexcept;
} // namespace PrecisionCompatibility
