// mote: check --programs
// MAX_VARS: the ninth let is refused, naming the limit.
program p {
    out data: 1 pin
    let v1 = 1
    let v2 = 2
    let v3 = 3
    let v4 = 4
    let v5 = 5
    let v6 = 6
    let v7 = 7
    let v8 = 8
    let v9 = 9 // error@+0: this program body has more than MAX_VARS = 8 variables
    loop { data = v1 }
}
