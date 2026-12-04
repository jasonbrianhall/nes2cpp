# Example Usage
python tools/trace2asm.py game.nes game.s --trace traces/game.trace   # also writes game.cfg, game.chr
ca65 game.s -o game.o && ld65 -C game.cfg game.o -o rebuilt.nes        # same bytes as game.nes
