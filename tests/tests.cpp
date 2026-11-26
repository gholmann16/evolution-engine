#include <state.hpp>
#include "fingerprint.hpp"
#include "crc8.cpp"
#include "output.cpp"
#include "tic_off.cpp"
#include "tictactoe.cpp"
#include "tournament_toe.cpp"
#include "chess.hpp"
#include "go.hpp"
#include "add.cpp"

Test * tests[] = {
    new Crc8(),
    new Output(),
    new Tic_Off(),
    new TicTacToe(),
    new Tournament_Toe(),
    new Board_Off<Chess>(),
    new Board_Off<Go>(),
    new Add(),
};

const char * test_names[] = {
    "Crc8",
    "Output",
    "Tic_Off",
    "TicTacToe",
    "Tournament_Toe",
    "Chess_Off",
    "Go_Off",
    "Add",
};

int num_tests = sizeof(tests) / sizeof(Test *);
