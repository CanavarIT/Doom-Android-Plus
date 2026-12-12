#ifndef ANDROID_UI_H
#define ANDROID_UI_H

struct ANativeActivity;

struct ANativeActivity *Android_GetActivity(void);
char *Android_GetDataDir(void);

// Native Android dialog + system keyboard
void Android_AskSaveName(const char *initial);
// 0: still typing, 1: confirmed (name filled), -1: cancelled
int Android_PollSaveName(char *name, int size);

void I_MA_MusicSuspend(int suspended);

#endif
