/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file sprite_smoothing.h Enlarging of sprites which lack artwork for the closer zoom levels. */

#ifndef SPRITE_SMOOTHING_H
#define SPRITE_SMOOTHING_H

#include "spriteloader/spriteloader.hpp"

void SmoothEnlargeSprite(const SpriteLoader::Sprite &src, SpriteLoader::Sprite &dest, uint passes);

#endif /* SPRITE_SMOOTHING_H */
