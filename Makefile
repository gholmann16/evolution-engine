CFLAGS := -Wall -c -O3 -g -Wno-deprecated-declarations -std=c++20 -march=native -flto -ftls-model=initial-exec -I. -pthread
LDLIBS := -flto -g -pthread

# make DEBUG=1 for sanitizers; make clean when switching
ifdef DEBUG
CFLAGS := -Wall -c -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -Wno-deprecated-declarations -std=c++20 -ftls-model=initial-exec -I. -pthread
LDLIBS := -g -pthread -fsanitize=address,undefined
endif

# NetworkGPU runs on Metal, so only macOS builds the GPU object
ifeq ($(shell uname),Darwin)
GPU := metal.o
LDLIBS += -framework Metal -framework Foundation
endif

monolith.out: cli.o runner.o engines.o tests.o evolvers.o $(GPU)
	g++ $(LDLIBS) cli.o runner.o engines.o tests.o evolvers.o $(GPU) -o monolith.out

web.out: web.o runner.o engines.o tests.o evolvers.o $(GPU)
	g++ $(LDLIBS) web.o runner.o engines.o tests.o evolvers.o $(GPU) -o web.out

# Objects

tests.o: state.hpp tests/tests.cpp tests/crc8.cpp tests/output.cpp tests/tic_off.cpp tests/tictactoe.cpp tests/tournament_toe.cpp tests/tictactoe_common.hpp tests/hall_of_fame.hpp tests/fingerprint.hpp tests/chess.hpp tests/go.hpp tests/add.cpp
	g++ $(CFLAGS) tests/tests.cpp

evolvers.o: state.hpp evolvers/evolvers.cpp evolvers/standard.hpp evolvers/above_average.cpp evolvers/squarelite.cpp evolvers/top_10_percent.cpp
	g++ $(CFLAGS) evolvers/evolvers.cpp

engines.o: state.hpp jev.hpp engines/engines.cpp engines/brainfuck_based/assembler.cpp engines/brainfuck_based/brainfuck.cpp engines/brainfuck_based/brainfuck_base.hpp engines/brainfuck_based/skipfuck.cpp engines/neural_based/network.cpp engines/neural_based/baldwinian.cpp engines/neural_based/lamarckian.cpp engines/neural_based/guided.cpp engines/neural_based/jev.cpp engines/neural_based/network_gpu.cpp engines/neural_based/learning_gpu.cpp engines/neural_based/metal.hpp engines/neural_based/brain.hpp
	g++ $(CFLAGS) engines/engines.cpp

cli.o: state.hpp cli.cpp
	g++ $(CFLAGS) cli.cpp

runner.o: state.hpp runner.cpp
	g++ $(CFLAGS) runner.cpp

metal.o: engines/neural_based/metal.mm engines/neural_based/metal.hpp
	g++ $(CFLAGS) -fobjc-arc engines/neural_based/metal.mm

web.o: state.hpp web.cpp
	g++ $(CFLAGS) web.cpp

clean:
	rm *.o
	rm *.out
