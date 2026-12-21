// nes2cpp code recorder (build tool, not part of converted games).
//
// Stands in for the generated Game.cpp: every instruction runs through the
// runtime's 6502 interpreter (Interpreter.cpp) on the normal runtime (same
// PPU/APU/memory map/mapper), which logs every (PRG chunk, address) that
// runs as an instruction, plus every place that is entered by something
// other than falling through or a direct jump/branch within the same chunk
// (RTS, RTI, JMP (ind), vectors, cross-bank calls). converter/banked.py uses
// that record to know where the code is and which bank a call into the
// switchable window lands in.
//
// The record is merged into the file named by NES2CPP_TRACE (so several play
// sessions add up); it's written every few seconds and when the program
// exits. Save states (F5-F8, Ctrl+F5-F8) work here too, so one session can
// go back and take another path; they're kept apart from the game's own
// (<game>-trace1.sav ...).

#include "Engine.hpp"

void Engine::loadConstantData() {}

int Engine::runChunk(int, int pc) { return pc; }   // unused by the recorder
int Engine::runRam(int, int pc) { return pc; }     // (ramNative stays nullptr: RAM code is interpreted and logged)

void Engine::code(int mode)
{
    interruptUsesStack = true;
    resumable = true;         // save states: any instruction is a safe point here
    native = nullptr;         // nothing translated: interpret (and log) it all
    int pc = mode == 2 ? resumePc : readWord(mode == 0 ? 0xfffc : mode == 3 ? 0xfffe : 0xfffa);
    while (pc != RTI_RESULT) pc = interpret(pc);
}
