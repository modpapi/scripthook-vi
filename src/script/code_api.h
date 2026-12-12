// PORTABLE. The game-code functions of ABI 1.14 as script functions (docs/SCRIPTING.md, "The game's code"): what
// GameCode and Memory are in ScriptHookVI.Net, for Lua and JavaScript. Listed in compat.cpp's table.
#pragma once
#include "env.h"

namespace shvi::script::code {

bool GameImage(Env&, const Args&, Args&, std::string&);
bool GameFind(Env&, const Args&, Args&, std::string&);
bool GameRelative(Env&, const Args&, Args&, std::string&);
bool GameCall(Env&, const Args&, Args&, std::string&);
bool GameCallInScriptHeap(Env&, const Args&, Args&, std::string&);
bool GameHook(Env&, const Args&, Args&, std::string&);
bool GameHookCalls(Env&, const Args&, Args&, std::string&);
bool GameHookReturn(Env&, const Args&, Args&, std::string&);
bool GameUnhook(Env&, const Args&, Args&, std::string&);
bool InvokeNative(Env&, const Args&, Args&, std::string&);
bool MemoryRead(Env&, const Args&, Args&, std::string&);
bool MemoryWrite(Env&, const Args&, Args&, std::string&);
bool MemoryReadFloat(Env&, const Args&, Args&, std::string&);
bool MemoryWriteFloat(Env&, const Args&, Args&, std::string&);
bool MemoryReadString(Env&, const Args&, Args&, std::string&);
bool MemoryAlloc(Env&, const Args&, Args&, std::string&);
bool MemoryAllocString(Env&, const Args&, Args&, std::string&);
bool MemoryFree(Env&, const Args&, Args&, std::string&);

// Removes every hook scripts of this process made (the runtime plugin is unloading).
void RemoveAllHooks(const shvi_api* api);

}  // namespace shvi::script::code
