#pragma once

#include <string>

struct Actor;

/**
 * @brief Client-only logging of what the Precision mod does with melee contacts, through Precision's own API.
 *
 * Precision replaces the game's melee hit detection with collisions of the weapon against the target's body. In
 * multiplayer, swings at other players' characters and the NPCs another client runs mostly miss while they stand still,
 * although Precision's debug drawing shows their colliders in place. This tells apart a contact that Precision never
 * reports (no "[PrecisionDiag] pre-hit" line) from one that it reports but the game then refuses (a pre-hit line followed
 * by a [MeleeDiag] miss). "[PrecisionDiag] contact" lines show the weapon touching an actor in the physics step, before
 * Precision's own filters (hostility, teammates, iframes), so a contact without a pre-hit was dropped by those filters and
 * no contact at all means the physics never let the bodies touch. Lines start with "[PrecisionDiag]". Does nothing when Precision isn't loaded, and changes no hit.
 */
namespace PrecisionDiagnostics
{
// Finds Precision and registers the pre-hit callback once. Called every frame, cheap after the first call.
void Update() noexcept;
// What Precision thinks of apActor as a target, for the [MeleeDiag] lines. Empty when Precision isn't loaded.
std::string DescribeTarget(Actor* apActor) noexcept;
} // namespace PrecisionDiagnostics
