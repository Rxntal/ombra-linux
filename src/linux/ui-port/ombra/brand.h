// src/ombra/brand.h with Linux's program names.
#pragma once
#include_next <ombra/brand.h>
#undef OMBRA_ENGINE_EXE
#undef OMBRA_UI_EXE
#define OMBRA_ENGINE_EXE "ombra"
#define OMBRA_UI_EXE "ombra-ui"
