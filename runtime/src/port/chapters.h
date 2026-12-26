// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port::Chapters {

enum class Chapter { Title, Forest, Room, City, Citadel };

/// True when the code for the game's events is the one that Patch changes.
bool IsKnown(const Patcher& patcher);

/// Listens to the events that the levels tell each other of.
void Patch(const Patcher& patcher);

/// Where the player is.
Chapter Current();

/// Leads the player to a later chapter, through those in between.
void GoTo(Chapter chapter);

/// True while the player is on the way there.
bool IsGoing();

/// The game calls this in every frame, in a thread of its own.
void OnFrame();

} // namespace Port::Chapters
