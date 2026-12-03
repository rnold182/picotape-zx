#pragma once
#include <Arduino.h>
#include <vector>

#include "tape_gen.h"

// Plays .TAP and .TZX files.
// Core 0 runs TapeGen, which turns the file into pulse words in a ring buffer;
// core 1 feeds those words to the PIO and acts on the markers between them.
namespace player {

enum class State : uint8_t { Idle, Playing, Paused, Done };

// --- core 0 ---
// Read a file's block list without playing it.
bool scan(const char* path, std::vector<TapBlock>& out);
bool open(const char* path, int startBlock = 0);  // index blocks and start playing
bool seek(int block);         // restart the open (or just finished) file at a block
void togglePause();           // resuming inside a block restarts that block
void stop();                  // abort playback and close the file
void service();               // call from loop(): keeps the pulse buffer full, detects the end
bool busy();                  // true while a file is open or the engine runs
State state();
bool stoppedByTape();         // paused by a TZX stop block / "stop after data"
int currentBlock();           // -1 before the first block
uint32_t bytesPlayed();
uint32_t fileSize();
uint32_t unsupportedBlocks(); // blocks that had to be skipped (e.g. compressed CSW)
const std::vector<TapBlock>& blocks();
String describe(const TapBlock& b);

// --- core 1 ---
void engineBegin();
void engineLoop();

}  // namespace player
