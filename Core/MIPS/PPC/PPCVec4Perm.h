// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include "Common/CommonTypes.h"

// VPERM control bytes for the PPC JIT's Vec4Blend (16 masks) and Vec4Shuffle
// (256 shuffles) lowering. VPERM indexes the 32-byte concatenation vA || vB,
// so 0-15 pick a byte of the first source and 16-31 a byte of the second.
//
// Lives in a header so the qemu-ppc harness can run the very same table the JIT
// uses (tests/ppc_qemu/emitter_test.cpp).
struct Vec4PermTables {
	u8 blend[16][16];
	u8 shuffle[256][16];

	constexpr Vec4PermTables() : blend{}, shuffle{} {
		for (int mask = 0; mask < 16; mask++) {
			for (int i = 0; i < 4; i++) {
				for (int j = 0; j < 4; j++) {
					blend[mask][i * 4 + j] = (u8)((((mask >> i) & 1) ? 16 : 0) + i * 4 + j);
				}
			}
		}
		for (int shuf = 0; shuf < 256; shuf++) {
			for (int i = 0; i < 4; i++) {
				const int lane = (shuf >> (i * 2)) & 3;
				for (int j = 0; j < 4; j++) {
					shuffle[shuf][i * 4 + j] = (u8)(lane * 4 + j);
				}
			}
		}
	}
};

// 16-byte aligned because the JIT loads entries with LVX; every entry is 16 bytes.
alignas(16) inline constexpr Vec4PermTables vec4PermTables;
