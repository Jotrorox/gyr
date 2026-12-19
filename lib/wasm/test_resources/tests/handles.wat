(component
  ;; The factory owns the representation and records each destructor call.
  (component $factory
    (core module $state
      (global $n (mut i32) (i32.const 0))
      (func (export "destroy") (param i32)
        global.get $n local.get 0 i32.add global.set $n)
      (func (export "total") (result i32) global.get $n)
      (func (export "peek") (param i32) (result i32) local.get 0))
    (core instance $s (instantiate $state))
    (type $item (resource (rep i32) (dtor (core func $s "destroy"))))
    (export $public "item" (type $item))
    (core func $new (canon resource.new $item))
    (core func $rep (canon resource.rep $item))
    (core func $drop (canon resource.drop $item))
    (core module $wrap
      (import "" "new" (func $new (param i32) (result i32)))
      (import "" "rep" (func $rep (param i32) (result i32)))
      (import "" "drop" (func $drop (param i32)))
      (func (export "make") (param i32) (result i32) (local i32)
        local.get 0 call $new local.tee 1 call $rep local.get 0
        i32.ne if unreachable end local.get 1)
      (func (export "destroy") (param i32) local.get 0 call $drop))
    (core instance $w (instantiate $wrap
      (with "" (instance (export "new" (func $new)) (export "rep" (func $rep))
                         (export "drop" (func $drop))))))
    (func (export "make") (param "n" u32) (result (own $public))
      (canon lift (core func $w "make")))
    (func (export "peek") (param "x" (borrow $public)) (result u32)
      (canon lift (core func $s "peek")))
    (func (export "destroy") (param "x" (own $public))
      (canon lift (core func $w "destroy")))
    (func (export "total") (result u32) (canon lift (core func $s "total"))))
  (instance $a (instantiate $factory))
  (alias export $a "item" (type $t))
  (instance $other (instantiate $factory))
  (alias export $other "item" (type $other-t))
  ;; An unrelated borrower must explicitly drop a borrowed handle.
  (component $borrower
    (import "item" (type $t (sub resource)))
    (core func $drop (canon resource.drop $t))
    (core module $mod
      (import "" "drop" (func $drop (param i32)))
      (func (export "visit") (param i32) local.get 0 call $drop)
      (func (export "leak") (param i32)))
    (core instance $i (instantiate $mod (with "" (instance (export "drop" (func $drop))))))
    (func (export "visit") (param "x" (borrow $t)) (canon lift (core func $i "visit")))
    (func (export "leak") (param "x" (borrow $t)) (canon lift (core func $i "leak"))))
  (instance $b (instantiate $borrower (with "item" (type $t))))
  ;; Pass on a borrow and drop the outer loan only after the nested
  ;; borrower returns. A simultaneous transfer of its owner is illegal.
  (component $relay
    (import "item" (type $t (sub resource)))
    (import "visit" (func $visit (param "x" (borrow $t))))
    (core func $call (canon lower (func $visit)))
    (core func $drop (canon resource.drop $t))
    (core module $mod
      (import "" "visit" (func $visit (param i32)))
      (import "" "drop" (func $drop (param i32)))
      (func (export "relay") (param i32)
        local.get 0 call $visit local.get 0 call $drop)
      (func (export "both") (param i32 i32)
        local.get 0 call $drop local.get 1 call $drop))
    (core instance $i (instantiate $mod (with "" (instance
      (export "visit" (func $call)) (export "drop" (func $drop))))))
    (func (export "relay") (param "x" (borrow $t)) (canon lift (core func $i "relay")))
    (func (export "both") (param "x" (borrow $t)) (param "y" (own $t))
      (canon lift (core func $i "both"))))
  (instance $r (instantiate $relay
    (with "item" (type $t)) (with "visit" (func $b "visit"))))
  (core func $make (canon lower (func $a "make")))
  (core func $peek (canon lower (func $a "peek")))
  (core func $destroy (canon lower (func $a "destroy")))
  (core func $total (canon lower (func $a "total")))
  (core func $visit (canon lower (func $r "relay")))
  (core func $both (canon lower (func $r "both")))
  (core func $other-drop (canon resource.drop $other-t))
  (core func $leak (canon lower (func $b "leak")))
  (core func $drop (canon resource.drop $t))
  (core module $main
    (import "" "make" (func $make (param i32) (result i32)))
    (import "" "peek" (func $peek (param i32) (result i32)))
    (import "" "destroy" (func $destroy (param i32)))
    (import "" "total" (func $total (result i32)))
    (import "" "visit" (func $visit (param i32)))
    (import "" "leak" (func $leak (param i32)))
    (import "" "drop" (func $drop (param i32)))
    (import "" "other-drop" (func $other-drop (param i32)))
    (import "" "both" (func $both (param i32 i32)))
    (func (export "wrong") i32.const 5 call $make call $other-drop)
    (func (export "conflict") (local i32)
      i32.const 5 call $make local.tee 0 local.get 0 call $both)
    (func (export "run") (result i32) (local i32)
      i32.const 21 call $make local.tee 0 call $visit
      local.get 0 call $peek
      local.get 0 call $destroy
      i32.const 7 call $make call $drop
      call $total i32.add)
    (func (export "stale") (local i32)
      i32.const 8 call $make local.tee 0 call $destroy local.get 0 call $drop)
    (func (export "leak") i32.const 3 call $make call $leak)
    (func (export "forged") i32.const 0 call $drop))
  (core instance $i (instantiate $main
    (with "" (instance (export "make" (func $make)) (export "peek" (func $peek))
                       (export "destroy" (func $destroy)) (export "total" (func $total))
                       (export "visit" (func $visit)) (export "leak" (func $leak))
                       (export "other-drop" (func $other-drop)) (export "both" (func $both))
                       (export "drop" (func $drop))))))
  (func (export "wrong") (canon lift (core func $i "wrong")))
  (func (export "conflict") (canon lift (core func $i "conflict")))
  (func (export "run") (result u32) (canon lift (core func $i "run")))
  (func (export "stale") (canon lift (core func $i "stale")))
  (func (export "leak") (canon lift (core func $i "leak")))
  (func (export "forged") (canon lift (core func $i "forged"))))
