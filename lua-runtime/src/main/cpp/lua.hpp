#pragma once
// lua.hpp — тонкая C++-обёртка как в официальном дистрибутиве Lua.
// В git-репозитории lua/lua этого файла нет, а мосту удобнее один include.
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}
