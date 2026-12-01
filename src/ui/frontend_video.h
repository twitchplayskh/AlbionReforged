#pragma once
namespace fve {
void FrontEndVideoListState(void* list, int state);   // from the CFrontEndList state hook
void FrontEndVideoFrame(void* list);                  // from the CFrontEndList update hook
void FrontEndVideoPresent();   // once per presented frame
void FrontEndVideoCommit();                           // with the game's Apply
// The page is open: its Screen Aspect Ratio row shows `value` (the resolution changed it).
bool FrontEndVideoShowAspect(int value);
bool FrontEndVideoShowResolution(int value);   // same for the Resolution slider
}
