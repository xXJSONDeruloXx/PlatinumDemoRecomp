// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

namespace Vulkan {
class Presenter;
}

namespace Port {

/// Makes the pipelines that the game will need, and shows how far that is.
void PreparePipelines(Vulkan::Presenter& presenter);

} // namespace Port
