// mote: check --std . --programs
// Program bodies are parsed by std.program; a standard library without
// it (here: this directory) is an error at the program.
program p { // error@+0: program bodies are parsed by std.program, which no standard library loaded here has (use --std DIR or MOTE_STD)
    wait 1
}
