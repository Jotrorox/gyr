// mote: check --programs
// MAX_NEST: blocks and parentheses open at once.
program p {
    out data: 1 pin
    loop 2 {
        loop 2 {
            loop 2 {
                loop 2 {
                    loop 2 {
                        loop 2 {
                            loop 2 {
                                loop 2 {
                                    loop 2 {
                                        loop 2 {
                                            loop 2 {
                                                loop 2 {
                                                    loop 2 {
                                                        loop 2 {
                                                            loop 2 {
                                                                data = ((1)) // error@+0: blocks and parentheses nest deeper than MAX_NEST = 16 in this program body
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
