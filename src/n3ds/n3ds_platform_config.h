#pragma once

#define N3DS_FORCE_OLD3DS_MODE 0

// Where the game's files are read from: the SD folder, except in a hardware test build, which reads the player's files and
// writes only to its own N3DS_SD_DIR.
#ifndef N3DS_GAME_DIR
#define N3DS_GAME_DIR N3DS_SD_DIR
#endif
// Game folder on the SD card: data.win, preprocessed gfx/ and saves. romfs:/ is searched first.
#ifndef N3DS_SD_DIR
#define N3DS_SD_DIR "sdmc:/3ds/butterscotch/"
#endif
