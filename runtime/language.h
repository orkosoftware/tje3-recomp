// The language of the program this build was translated from, and our own texts in it.
// The US disc has one program; the European disc has one per language. The game's own
// texts are in those programs; tr() is for the words this port adds (menus, prompts).
#pragma once

#ifndef TJE_LANG
#define TJE_LANG 0          // 0 US English, 1 UK English, 2 French, 3 German, 4 Italian, 5 Spanish
#endif

namespace tje {

// The text in this build's language, in the game's own character set (Latin-1); the
// English itself where there is no translation. The result stays valid.
const char* tr(const char* english);

// A language's own name for the Language menu ("Deutsch"), from the word the program is known by ("german").
const char* language_name(const char* id);

}  // namespace tje
