// Engine.h: Csound engine interface
// Copyright (C) 2025 Victor Lazzarini.

// This file is part of Csound.

// The Csound Library is free software; you can redistribute it
// and/or modify it under the terms of the GNU Lesser General Public
// License as published by the Free Software Foundation; either
// version 2.1 of the License, or (at your option) any later version.

// Csound is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Lesser General Public License for more details.

// You should have received a copy of the GNU Lesser General Public
// License along with Csound; if not, write to the Free Software
// Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA

#pragma once
#include "csound_types.h"

#ifdef __cplusplus
extern "C" {
#endif

void start_csound(void);
void stop_csound(void);
void set_volume(cs_float32 value);
void set_octave(cs_float32 value);

#ifdef __cplusplus
}
#endif

